import { prepareBlueprintEdits, type BlueprintEdit, type BlueprintScalarEdit } from "./blueprint-document-editor.js";
import { readBlueprintDocument, type JsonObject } from "./blueprint-document-reader.js";
import {
  appendArrayItemRange, applyTextRanges, arrayRemovalRanges, declaredStaticPorts, serializeTopologyJson, type TextRange,
} from "./blueprint-topology.js";
import { indexJsonValueSpans, JSON_SPAN_LIMITS, type JsonValueSpan } from "./json-value-spans.js";
import type { PluginRegistry } from "./plugin-registry.js";
import { decimal, fields, invalid, nativeEdit, type Op, type Read, unavailable, uniqueIndex } from "./qbg-apply-ops.js";
import { QbgError } from "./qbg-core.js";

type Span = JsonValueSpan;
const members = (read: Read, key: string) => read.document[key] as readonly JsonObject[];

function prepare(read: Read, edits: BlueprintEdit[], registry: PluginRegistry): Read {
  const result = prepareBlueprintEdits(read.sourceText, edits, registry);
  if (result.status === "prepared") return result.readResult;
  const exit = result.code === "INVALID_EDIT" || result.code === "RESOURCE_LIMIT" ? 2
    : result.code === "PROPERTY_CONTRACT" || result.code === "CANDIDATE_REJECTED" ? 5 : 6;
  throw new QbgError(exit, result.code, result.diagnostics[0]?.message ?? result.code, result.diagnostics);
}

// Object.is distinguishes -0, but an existing decimal may already have
// rounded during parsing. Edits have passed the parser's round-trip check.
function sameScalar(text: string, span: Span, value: unknown): boolean {
  const token = text.slice(span.start, span.end);
  return Object.is(JSON.parse(token), value) && (typeof value !== "number" || decimal(token) === decimal(String(value)));
}

// A field such as interfaceContract may itself contain opaque JSON. When
// shapes agree, only replace changed leaves. Visiting in reverse source order
// lets us splice all replacements in one pass without recursive descent.
function replacement(text: string, field: Span, value: unknown): TextRange[] {
  const pending: [Span, unknown][] = [[field, value]];
  let boundary = field.end;
  const pieces: string[] = [];
  while (pending.length) {
    const [span, next] = pending.pop()!;
    if (span.items && Array.isArray(next) && span.items.length === next.length) {
      span.items.forEach((item, i) => pending.push([item, next[i]]));
      continue;
    }
    if (span.members && next && typeof next === "object" && !Array.isArray(next)) {
      const keys = Object.keys(next);
      if (keys.length === span.members.size && keys.every(key => span.members!.has(key))) {
        for (const [key, child] of span.members) pending.push([child, (next as Record<string, unknown>)[key]]);
        continue;
      }
    }
    if (span.kind === "scalar" && sameScalar(text, span, next)) continue;
    pieces.push(text.slice(span.end, boundary), serializeTopologyJson(next));
    boundary = span.start;
  }
  if (!pieces.length) return [];
  pieces.push(text.slice(field.start, boundary));
  return [{ start: field.start, end: field.end, text: pieces.reverse().join("") }];
}

// Authorize the full scalar group first, including duplicate targets. The
// editor canonicalizes edited literals, so omit equivalent values on replay
// to keep escapes, decimal notation and the original digest intact.
function scalars(read: Read, edits: BlueprintScalarEdit[], registry: PluginRegistry): Read {
  const approved = prepare(read, edits, registry);
  if (approved.sourceText === read.sourceText) return approved;
  const root = indexJsonValueSpans(read.sourceText).members!;
  const changed = edits.filter(edit => {
    if (edit.kind === "project-name") return !sameScalar(read.sourceText, root.get("projectName")!, edit.value);
    const node = root.get("nodes")!.items![edit.sourceIndex].members!;
    const target = edit.kind === "node-property"
      ? node.get("properties")!.members!.get(edit.property)!
      : node.get("ports")!.items![edit.portIndex].members!.get("name")!;
    return !sameScalar(read.sourceText, target, edit.value);
  });
  if (changed.length === 0) return read;
  return changed.length === edits.length ? approved : prepare(read, changed, registry);
}

// Replace only named values. Object-level replacement would discard extension
// keys and round unrelated opaque numbers through JavaScript.
function patch(text: string, span: Span, changes: Record<string, unknown>): TextRange[] {
  return Object.entries(changes).flatMap(([key, value]) => {
    const field = span.members?.get(key);
    if (!field) unavailable("Missing field: " + key);
    return replacement(text, field, value);
  });
}

function bindingRanges(read: Read, span: Span, op: Op): TextRange[] {
  const bindings = members(read, "driverBindings");
  if (op.kind === "add-driver-binding") {
    const binding = op.binding;
    if (!binding || typeof binding !== "object" || !("id" in binding) || typeof binding.id !== "string" || !binding.id)
      invalid("A new binding requires a non-empty id");
    if (bindings.some(b => b.id === binding.id)) unavailable("Driver binding ID already exists");
    return [appendArrayItemRange(read.sourceText, span, serializeTopologyJson(binding))];
  }
  const i = uniqueIndex(bindings, op.bindingId, "Driver binding");
  if (op.kind === "remove-driver-binding") return arrayRemovalRanges(span, [i]);
  fields(op.changes, ["unitId", "mode", "interfaceContract", "files"]);
  if (Object.keys(op.changes).length === 0) invalid("Expected driver binding changes");
  return patch(read.sourceText, span.items![i], op.changes);
}

function portRanges(read: Read, span: Span, op: Op, registry: PluginRegistry): TextRange[] {
  const i = uniqueIndex(read.document.nodes, op.nodeId, "Node");
  const node = read.nodes[i];
  if (node.kind !== "known") unavailable("Only a known node's ports can be edited");
  const ports = span.items![i].members!.get("ports")!;
  if (op.kind === "remove-port") {
    const index = uniqueIndex(node.data.ports, op.portId, "Port");
    for (const key of ["edges", "channels"]) {
      for (const item of members(read, key)) for (const side of ["source", "target"]) {
        const endpoint = item[side] as JsonObject;
        if (endpoint.nodeId === node.nodeId && endpoint.portId === op.portId)
          unavailable("Disconnect the port before removal");
      }
    }
    return arrayRemovalRanges(ports, [index]);
  }
  // Descriptor v1 declares only static ports. Support restoring a missing one
  // and repairing a mismatched one, without granting arbitrary port types.
  const definition = registry.getNode(node.typeId, node.nodeDefinitionVersion)!.declaration;
  const spec = declaredStaticPorts(definition).find(port => port.id === op.portId);
  if (!spec) unavailable("Port is not declared by the trusted node definition");
  if (op.name !== undefined && typeof op.name !== "string") invalid("Expected a port name");
  if (op.kind === "add-port") {
    if (node.data.ports.some(port => port.id === spec.id)) unavailable("Port ID already exists");
    const port = { ...spec, name: op.name ?? spec.name };
    return [appendArrayItemRange(read.sourceText, ports, serializeTopologyJson(port))];
  }
  const index = uniqueIndex(node.data.ports, spec.id, "Port");
  const port = node.data.ports[index];
  return patch(read.sourceText, ports.items![index], { ...spec, name: op.name ?? port.name });
}

function edgeRanges(read: Read, span: Span, op: Op, registry: PluginRegistry): TextRange[] {
  const edges = members(read, "edges");
  const i = uniqueIndex(edges, op.edgeId, "Edge");
  // Authorize both detach and reconnect through the existing editor. Use the
  // approved endpoint IDs and inferred kind, keeping order and endpoint data.
  const approved = prepare(read, [
    { kind: "remove-edge", edgeId: op.edgeId as string },
    { ...op, kind: "add-edge" } as BlueprintEdit,
  ], registry);
  const edge = members(approved, "edges").at(-1)!;
  const current = span.items![i];
  return [
    ...patch(read.sourceText, current, { kind: edge.kind }),
    ...["source", "target"].flatMap(side =>
      patch(read.sourceText, current.members!.get(side)!, edge[side] as JsonObject)),
  ];
}

function extend(read: Read, op: Op, registry: PluginRegistry): Read {
  const root = indexJsonValueSpans(read.sourceText).members!;
  const ranges = op.kind === "update-edge" ? edgeRanges(read, root.get("edges")!, op, registry)
    : op.kind.endsWith("-port") ? portRanges(read, root.get("nodes")!, op, registry)
    : bindingRanges(read, root.get("driverBindings")!, op);
  const text = applyTextRanges(read.sourceText, ranges);
  if (text.length > JSON_SPAN_LIMITS.sourceLength) invalid("Edited Blueprint exceeds 8 MiB");
  const next = readBlueprintDocument(text, registry);
  if (next.status !== "read") throw new QbgError(4, "CANDIDATE_REJECTED", "Edited Blueprint violates its schema", next.diagnostics);
  return next;
}

function group(kind: string) {
  if (kind === "project-name" || kind === "port-name" || kind === "node-property") return "scalar";
  if (kind === "update-edge" || kind.endsWith("-port") || kind.endsWith("-driver-binding")) return "extension";
  return "topology";
}

export function prepareBatch(read: Read, ops: Op[], registry: PluginRegistry): Read {
  for (let i = 0; i < ops.length;) {
    const start = i, op = ops[i++], family = group(op.kind);
    try {
      if (family === "extension") {
        read = extend(read, op, registry);
      } else {
        // Keep scalar overlaps and batched removals in a single editor pass.
        while (i < ops.length && group(ops[i].kind) === family) i++;
        const edits = ops.slice(start, i).map(item => nativeEdit(item, read));
        read = family === "scalar" ? scalars(read, edits as BlueprintScalarEdit[], registry) : prepare(read, edits, registry);
      }
    } catch (error) {
      if (!(error instanceof QbgError)) throw error;
      throw new QbgError(error.exitCode, error.code, error.message, error.diagnostics,
        { writeState: "not-written", firstOp: start, lastOp: i - 1 });
    }
  }
  return read;
}
