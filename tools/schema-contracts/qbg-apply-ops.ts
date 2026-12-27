import type { BlueprintEdit } from "./blueprint-document-editor.js";
import type { BlueprintDocumentReadResult, JsonObject } from "./blueprint-document-reader.js";
import { copyTopologyJson, serializeTopologyJson } from "./blueprint-topology.js";
import { indexJsonValueSpans, JsonSpanError, JSON_SPAN_LIMITS } from "./json-value-spans.js";
import { QbgError } from "./qbg-core.js";

export type Read = Extract<BlueprintDocumentReadResult, { status: "read" }>;
export type Op = Record<string, unknown> & { kind: string };

export function invalid(message: string): never { throw new QbgError(2, "INVALID_EDIT", message); }
export function unavailable(message: string): never { throw new QbgError(6, "TARGET_UNAVAILABLE", message); }

export function fields(value: unknown, allowed: readonly string[]): asserts value is Record<string, unknown> {
  if (!value || typeof value !== "object" || Array.isArray(value)) invalid("Expected an object");
  const extra = Object.keys(value).find(key => !allowed.includes(key));
  if (extra !== undefined) invalid("Unexpected field: " + extra);
}

export function uniqueIndex(items: readonly JsonObject[], id: unknown, label: string): number {
  if (typeof id !== "string" || !id) invalid("Expected a non-empty " + label + " ID");
  const index = items.findIndex(item => item.id === id);
  if (index < 0 || items.some((item, i) => i !== index && item.id === id))
    unavailable(label + " ID is missing or ambiguous");
  return index;
}

// Compare decimal values, allowing equivalent forms such as 0.10 and 1e-1.
// JSON.parse alone would silently round a high-precision edit before preview.
export function decimal(token: string): string {
  const [mantissa, exponent = "0"] = token.toLowerCase().split("e");
  const [whole, fraction = ""] = mantissa.replace(/^-/, "").split(".");
  const digits = (whole + fraction).replace(/^0+/, "");
  if (!digits) return "0";
  let end = digits.length;
  while (digits[end - 1] === "0") --end;
  const significant = digits.slice(0, end);
  return significant + "e" + (Number(exponent) - fraction.length + digits.length - significant.length);
}

function parseJson(text: string): unknown {
  if (Buffer.byteLength(text) > JSON_SPAN_LIMITS.sourceLength) invalid("Operations exceed 8 MiB");
  try {
    indexJsonValueSpans(text);
    return JSON.parse(text, (_key, value, context?: { source: string }) => {
      if (typeof value === "number" && (!Number.isFinite(value) || (Number.isInteger(value) && !Number.isSafeInteger(value))
        || !context || decimal(context.source) !== decimal(String(value)))) {
        invalid("An edit number cannot round-trip safely. Use an exact string if the contract allows it.");
      }
      return value;
    });
  } catch (error) {
    if (error instanceof QbgError) throw error;
    if (error instanceof JsonSpanError) throw new QbgError(2, error.code, error.message);
    invalid("Expected a JSON operation array or scalar literal");
  }
}

const keys: Record<string, string[]> = {
  "project-name": ["value"],
  "port-name": ["nodeId", "sourceIndex", "portId", "portIndex", "value"],
  "node-property": ["nodeId", "sourceIndex", "property", "value", "valueLiteral"],
  "add-node": ["nodeId", "unitId", "typeId", "properties"],
  "remove-node": ["nodeId", "edgeIds"],
  "remove-selection": ["items"],
  "add-edge": ["edgeId", "from", "to"],
  "update-edge": ["edgeId", "from", "to"],
  "remove-edge": ["edgeId"],
  "add-port": ["nodeId", "portId", "name"],
  "update-port": ["nodeId", "portId", "name"],
  "remove-port": ["nodeId", "portId"],
  "add-driver-binding": ["binding"],
  "update-driver-binding": ["bindingId", "changes"],
  "remove-driver-binding": ["bindingId"],
};

export function parseOps(raw: unknown): Op[] {
  const data = parseJson(typeof raw === "string" ? raw : serializeTopologyJson(copyTopologyJson(raw)));
  if (!Array.isArray(data) || !data.length || data.length > 256) invalid("Expected an array of 1–256 operations");
  let remaining = 4096;
  for (const [i, item] of data.entries()) {
    if (typeof item?.kind !== "string" || !Object.hasOwn(keys, item.kind)) invalid(`Unknown operation at /ops/${i}`);
    fields(item, ["kind", ...keys[item.kind]]);
    if (item.kind === "add-edge" || item.kind === "update-edge") {
      fields(item.from, ["nodeId", "portId"]);
      fields(item.to, ["nodeId", "portId"]);
    }
    if (item.kind === "remove-selection") {
      if (!Array.isArray(item.items) || !item.items.length) invalid("Expected selected removals");
      for (const child of item.items) {
        if (child?.kind !== "remove-node" && child?.kind !== "remove-edge") invalid("Only leaf removals are allowed");
        fields(child, ["kind", ...keys[child.kind]]);
        remaining -= 1 + (Array.isArray(child.edgeIds) ? child.edgeIds.length : 0);
        if (remaining < 0) invalid("Too many selected items and incident edges");
      }
    }
  }
  // The main-branch editor understands leaf removals. Keep its 256-edit
  // budget and publish the resulting batch through a single store transaction.
  const ops = data.flatMap(item => item.kind === "remove-selection" ? item.items : [item]);
  if (ops.length > 256) invalid("A batch may include at most 256 expanded operations");
  return ops;
}

// Resolve IDs against the current document after preceding topology operations.
// The editor reauthorizes every index, property, literal and static-port name.
export function nativeEdit(op: Op, read: Read): BlueprintEdit {
  if (op.kind !== "node-property" && op.kind !== "port-name") return op as BlueprintEdit;
  const edit = { ...op };
  if ("nodeId" in edit) {
    const i = uniqueIndex(read.document.nodes, edit.nodeId, "Node");
    if ("sourceIndex" in edit && edit.sourceIndex !== i) unavailable("Node ID and index disagree");
    edit.sourceIndex = i;
  }
  if (op.kind === "port-name" && !("portIndex" in edit)) {
    const node = typeof edit.sourceIndex === "number" && read.nodes[edit.sourceIndex];
    if (!node) invalid("Expected a node ID or source index");
    edit.portIndex = uniqueIndex(node.data.ports, op.portId, "Port");
  }
  if ("valueLiteral" in edit) {
    if ("value" in edit || typeof edit.valueLiteral !== "string") invalid("Supply either value or valueLiteral");
    edit.value = parseJson(edit.valueLiteral);
  }
  return edit as BlueprintEdit;
}
