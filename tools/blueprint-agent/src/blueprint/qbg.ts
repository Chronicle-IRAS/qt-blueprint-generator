// The adapter only gives qbg the text of a checked snapshot and a relative
// display name. No project path is opened by qbg and trust is always bundled.
import { checkedJson, context, QbgError, type Result, type Source } from "../../vendor/qbg/tools/schema-contracts/qbg-core.js";
import { inspect, topology, validate } from "../../vendor/qbg/tools/schema-contracts/qbg-inspect.js";
import { readBlueprintDocument } from "../../vendor/qbg/tools/schema-contracts/blueprint-document-reader.js";
import { catalog } from "../../vendor/qbg/tools/schema-contracts/blueprint-project.js";
import { declaredStaticPorts } from "../../vendor/qbg/tools/schema-contracts/blueprint-topology.js";
import { parseOps, type Read } from "../../vendor/qbg/tools/schema-contracts/qbg-apply-ops.js";
import { prepareBatch } from "../../vendor/qbg/tools/schema-contracts/qbg-apply-edits.js";
import { AgentError, type Arguments } from "../contracts.ts";
import type { ProposalStore } from "../patches/index.ts";
import { checkCancelled, type WorkspaceFile } from "../workspace/index.ts";

function view(result: Result) {
  const { file, ...data } = (result.data ?? {}) as Arguments;
  // Diagnostics need stable codes and JSON pointers, never parser excerpts.
  const diagnostics = (result.diagnostics ?? []).map(({ code, severity, path }) => ({ code, severity, path }));
  return { ...data, diagnostics };
}

function inspectNode(read: Read, nodeId: string) {
  const matches = read.nodes.filter(node => node.nodeId === nodeId);
  if (matches.length !== 1)
    throw new AgentError("TARGET_UNAVAILABLE", "The node ID is missing or ambiguous.");
  const node = matches[0];
  const properties = node.data.properties;
  const fields = properties && typeof properties === "object" ? properties : {};
  const name = "name" in fields && typeof fields.name === "string" ? fields.name : "";
  const description = "description" in fields && typeof fields.description === "string" ? fields.description : "";
  return {
    nodeId, unitId: node.unitId, typeId: node.typeId, kind: node.kind,
    nodeDefinitionVersion: node.nodeDefinitionVersion, semanticValid: read.semanticValid,
    name: name.slice(0, 256), description: description.slice(0, 4096),
    truncated: name.length > 256 || description.length > 4096,
    ports: declaredStaticPorts(node.data),
  };
}

export async function query(name: string, args: Arguments, file: WorkspaceFile | undefined,
                            proposals: ProposalStore, signal: AbortSignal): Promise<unknown> {
  const source: Source | undefined = file && { file: file.path, sourceText: file.text, sha256: file.sha256 };
  const ref = file ? { path: file.path, sha256: file.sha256 } : {};
  const offset = args.offset as number | undefined;
  try {
    if (source) checkedJson(source.sourceText, 4);
    const ctx = await context(undefined, source);
    checkCancelled(signal);
    if (name === "list_node_types") {
      const { nodes, targets } = catalog(ctx.registry);
      return { ...ref, trust: ctx.trust, nodeTypes: nodes, targets };
    }
    if (!source) throw new AgentError("FILE_NOT_FOUND", "No blueprint found.");
    if (name === "inspect_blueprint") return { ...ref, ...view(inspect(ctx, source, offset)) };
    if (name === "inspect_connections") {
      const result = topology(ctx, source, offset);
      const { edges, channels, unitDependencies, counts, page, semanticValid } = result.data as Arguments;
      return { ...ref, semanticValid, edges, channels, unitDependencies, counts, page, diagnostics: view(result).diagnostics };
    }
    if (name === "validate_blueprint") return { ...ref, valid: true, ...view(validate(ctx, source, offset)) };

    const read = readBlueprintDocument(source.sourceText, ctx.registry);
    if (read.status !== "read") throw new AgentError("SCHEMA_INVALID", "Validate the blueprint before working with nodes.");
    if (name === "inspect_node") return { ...ref, ...inspectNode(read, args.nodeId as string) };
    if (name !== "propose_blueprint_edit") throw new AgentError("UNKNOWN_TOOL", "Unknown blueprint tool.");

    // qbg's parser checks each operation's exact fields. prepareBatch edits
    // source spans in memory, preserving unrelated literals and formatting.
    const after = prepareBatch(read, parseOps(args.ops), ctx.registry);
    if (!after.semanticValid)
      throw new AgentError("SEMANTIC_INVALID", "The proposed blueprint failed semantic validation.");
    checkCancelled(signal);
    return await proposals.register({
      kind: "blueprint", path: source.file, baseSha256: source.sha256,
      before: source.sourceText, after: after.sourceText,
    }, signal);
  } catch (error) {
    if (error instanceof AgentError) throw error;
    if (error instanceof QbgError) {
      if (name === "validate_blueprint" && (error.exitCode === 4 || error.exitCode === 5))
        return { ...ref, valid: false, schemaValid: error.exitCode !== 4, code: error.code, ...view(error) };
      throw new AgentError(error.code, "qbg rejected the request. Check the blueprint and operation fields.");
    }
    throw new AgentError("BLUEPRINT_ERROR", "Could not process the blueprint with the bundled qbg catalog.");
  }
}
