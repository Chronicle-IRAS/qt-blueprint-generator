import { createHash } from "node:crypto";
import { basename, dirname } from "node:path";
import { readBlueprintDocument, type JsonObject } from "./blueprint-document-reader.js";
import { loadBlueprintDocument, saveBlueprintDocument } from "./blueprint-document-store.js";
import { TopologyValueError } from "./blueprint-topology.js";
import { indexJsonValueSpans, JsonSpanError, JSON_SPAN_LIMITS, type JsonValueSpan } from "./json-value-spans.js";
import { prepareBatch } from "./qbg-apply-edits.js";
import { invalid, parseOps, type Read } from "./qbg-apply-ops.js";
import { QbgError, type Context, type Result, type Source } from "./qbg-core.js";

const digest = (text: string) => createHash("sha256").update(text, "utf8").digest("hex");

// Match by stable identity rather than array position. Compare the spans
// themselves so arbitrary precision numbers and deeply nested opaque data
// never pass through a second serializer or recursive object comparison.
function entities(read: Read) {
  const root = indexJsonValueSpans(read.sourceText).members!;
  const text = (span: JsonValueSpan) => read.sourceText.slice(span.start, span.end);
  const ids = (key: string) => {
    const spans = root.get(key)!.items!;
    return new Map((read.document[key] as readonly JsonObject[]).map((item, i) => [String(item.id), text(spans[i])]));
  };
  const ports = new Map<string, string>();
  for (const node of read.nodes) {
    const spans = root.get("nodes")!.items![node.sourceIndex].members!.get("ports")!.items!;
    node.data.ports.forEach((p, i) => ports.set(JSON.stringify([node.nodeId, p.id]), text(spans[i])));
  }
  return { nodes: ids("nodes"), edges: ids("edges"), driverBindings: ids("driverBindings"), ports };
}

function diff(before: Read, after: Read) {
  const a = entities(before), b = entities(after);
  function changes<T>(key: keyof typeof a, id: (key: string) => T) {
    const added: T[] = [], removed: T[] = [], modified: T[] = [];
    for (const [name, value] of b[key]) {
      if (!a[key].has(name)) added.push(id(name));
      else if (a[key].get(name) !== value) modified.push(id(name));
    }
    for (const name of a[key].keys()) if (!b[key].has(name)) removed.push(id(name));
    return { added, modified, removed };
  }
  return {
    projectName: before.document.projectName !== after.document.projectName,
    nodes: changes("nodes", id => id),
    edges: changes("edges", id => id),
    driverBindings: changes("driverBindings", id => id),
    ports: changes("ports", key => {
      const [nodeId, portId] = JSON.parse(key);
      return { nodeId, portId };
    }),
  };
}

export async function apply(
  ctx: Context, source: Source, ops: unknown, options: { dryRun: boolean; expectedSha256?: string },
): Promise<Result> {
  const { file, sourceText, sha256 } = source;
  const { dryRun, expectedSha256 } = options;
  if (expectedSha256 !== undefined && !/^[a-f0-9]{64}$/i.test(expectedSha256)) invalid("Expected a SHA-256 hex digest");
  if (sha256 !== digest(sourceText) || (expectedSha256 !== undefined && expectedSha256.toLowerCase() !== sha256))
    throw new QbgError(6, "CONFLICT", "Blueprint changed. Inspect the current version and preview again.");
  const registry = ctx.registry;
  const snapshot = registry.snapshot();
  const before = readBlueprintDocument(sourceText, registry);
  if (before.status !== "read") throw new QbgError(4, "SOURCE_REJECTED", "Invalid Blueprint", before.diagnostics);
  let after: Read;
  let metadataOnly: boolean;
  try {
    const batch = parseOps(ops);
    metadataOnly = batch.every(op => op.kind === "project-name");
    after = prepareBatch(before, batch, registry);
  } catch (error) {
    if (error instanceof TopologyValueError) throw new QbgError(2, error.code, error.message);
    if (error instanceof JsonSpanError) throw new QbgError(4, error.code, error.message);
    throw error;
  }
  if (Buffer.byteLength(after.sourceText) > JSON_SPAN_LIMITS.sourceLength) invalid("Edited Blueprint exceeds 8 MiB");
  const proposedSha256 = digest(after.sourceText);
  const summary = {
    file, dryRun, originalSha256: sha256, sha256, proposedSha256, writeState: "not-written",
    semanticValid: after.semanticValid, diff: diff(before, after),
  };
  // A project title is independent of plugin availability. Keep diagnostics
  // visible on that one preserving edit, without granting graph authority.
  if (!after.semanticValid && !metadataOnly)
    throw new QbgError(5, "SEMANTIC_INVALID", "Resolve the candidate's semantic errors", after.diagnostics, summary);
  if (dryRun) return { data: summary, diagnostics: after.diagnostics };
  if (basename(file) !== "blueprint.json")
    throw new QbgError(6, "PATH_UNSAFE", "Writes require blueprint.json in its own directory", [], summary);
  const directory = dirname(file);
  const result = sourceText === after.sourceText
    ? await loadBlueprintDocument(directory, registry)
    : await saveBlueprintDocument({ directory, mode: "overwrite", expectedSha256: sha256,
        expectedRegistrySnapshot: snapshot, sourceText: after.sourceText }, registry);
  if (result.status === "failed") {
    throw new QbgError(result.code === "IO_ERROR" ? 3 : 6, result.code, result.message, result.readResult?.diagnostics,
      { ...summary, writeState: result.writeState, retainedTempPath: result.retainedTempPath });
  }
  if (result.sha256 !== proposedSha256)
    throw new QbgError(6, "CONFLICT", "Blueprint changed during the operation", [], summary);
  return { data: { ...summary, sha256: result.sha256, writeState: result.status === "saved" ? result.writeState : "not-written" },
    diagnostics: result.readResult.diagnostics };
}
