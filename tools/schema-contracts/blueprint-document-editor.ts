import type { PluginRegistry } from "./plugin-registry.js";
import { readBlueprintDocument, type BlueprintDocumentReadResult } from "./blueprint-document-reader.js";
import type { Diagnostic } from "./semantic-validator.js";
import { indexJsonValueSpans, JsonSpanError, JSON_SPAN_LIMITS, type JsonValueSpan } from "./json-value-spans.js";
import { compileNodePropertiesSchema, evaluateNodeProperties } from "./plugin-descriptors.js";
import type { ErrorObject } from "ajv";
import { createHash } from "node:crypto";
import { isDeepStrictEqual } from "node:util";
import { saveBlueprintDocument, type BlueprintDocumentSaveResult } from "./blueprint-document-store.js";
import {
  appendArrayItemRange,
  applyTextRanges,
  arrayRemovalRanges,
  copyTopologyJson,
  declaredPropertyDefaults,
  declaredStaticPorts,
  mergeNodeProperties,
  serializeTopologyJson,
  TopologyValueError,
  type TextRange,
} from "./blueprint-topology.js";

export type Scalar = string | boolean | number | null;
export type BlueprintScalarEdit = Readonly<
  { kind: "project-name"; value: string } |
  { kind: "node-property"; sourceIndex: number; property: string; value: Scalar } |
  { kind: "port-name"; sourceIndex: number; portIndex: number; portId: string; value: string }
>;
export type BlueprintTopologyEdit = Readonly<
  { kind: "add-node"; nodeId: string; typeId: string; unitId: string; properties?: unknown } |
  { kind: "remove-node"; nodeId: string; edgeIds: readonly string[] } |
  { kind: "add-edge"; edgeId: string; from: { readonly nodeId: string; readonly portId: string }; to: { readonly nodeId: string; readonly portId: string } } |
  { kind: "remove-edge"; edgeId: string }
>;
export type BlueprintEdit = BlueprintScalarEdit | BlueprintTopologyEdit;
export type BlueprintEditedDocumentSaveRequest = Readonly<{ directory: string; sourceText: string; expectedSha256: string; edits: readonly BlueprintEdit[] }>;
type ReadDocument = Extract<BlueprintDocumentReadResult, { status: "read" }>;
export type BlueprintEditFailureCode = "SOURCE_REJECTED" | "ENCODING_INVALID" | "RESOURCE_LIMIT" | "DUPLICATE_KEY" | "INVALID_EDIT" | "TARGET_UNAVAILABLE" | "OVERLAPPING_EDITS" | "CANDIDATE_REJECTED" | "PROPERTY_CONTRACT" | "REGISTRY_CHANGED";
type EditFailure = Readonly<{ status: "failed"; code: BlueprintEditFailureCode; diagnostics: readonly Diagnostic[]; canGenerate: false }>;
export type BlueprintEditPreparationResult = Readonly<{
  status: "prepared"; sourceText: string; readResult: ReadDocument; diagnostics: readonly Diagnostic[]; canGenerate: false;
}> | EditFailure;
export type BlueprintEditedDocumentSaveResult = BlueprintDocumentSaveResult | (EditFailure & Readonly<{ writeState: "not-written" }>);
const failure = (code: BlueprintEditFailureCode, message: string, diagnostics?: readonly Diagnostic[]): EditFailure => Object.freeze({
  status: "failed", code, diagnostics: diagnostics ?? Object.freeze([Object.freeze({ code, severity: "error" as const, message, path: "" })]), canGenerate: false,
});
const own = (object: unknown, key: string): unknown => object && typeof object === "object" ? Object.getOwnPropertyDescriptor(object, key)?.value : undefined;
const scalar = (value: unknown): value is Scalar => value === null || typeof value === "string" || typeof value === "boolean" || (typeof value === "number" && Number.isFinite(value));
const isPlainJsonObject = (value: unknown): value is Record<string, unknown> => {
  if (value === null || typeof value !== "object" || Array.isArray(value)) return false;
  const prototype = Object.getPrototypeOf(value);
  return prototype === Object.prototype || prototype === null;
};
const topologyFailure = (error: unknown): EditFailure => error instanceof TopologyValueError
  ? failure(error.code, error.message)
  : failure("INVALID_EDIT", "Edit data must be JSON");
function propertyEligible(node: ReadDocument["nodes"][number], definition: {propertiesSchema: unknown}, property: string): boolean {
  return property !== "__proto__" && own(own(definition.propertiesSchema, "properties"), property) !== undefined &&
    !!node.data.properties && typeof node.data.properties === "object" && !Array.isArray(node.data.properties) && scalar(own(node.data.properties, property));
}
function portEligible(node: ReadDocument["nodes"][number], definition: {portMode: string; ports: readonly {id: string}[]}, portIndex: number, portId: string): boolean {
  return definition.portMode === "static" && node.data.ports[portIndex]?.id === portId &&
    node.data.ports.filter(p => p.id === portId).length === 1 && definition.ports.filter(p => p.id === portId).length === 1;
}
export interface BlueprintEditTargets {
  projectName: string;
  nodes: {sourceIndex: number; properties: {property: string; valueLiteral: string}[]; ports: {portIndex: number; portId: string; value: string}[]}[];
}
/** Declarative hints only; preparation reauthorizes every target and contract. */
export function blueprintEditTargets(read: ReadDocument, registry: PluginRegistry): BlueprintEditTargets {
  return {projectName: String(read.document.projectName), nodes: read.nodes.flatMap(node => {
    if (node.kind !== "known") return [];
    const definition = registry.getNode(node.typeId, node.nodeDefinitionVersion)!.declaration;
    const properties = Object.keys(node.data.properties && typeof node.data.properties === "object" ? node.data.properties : {}).filter(property => propertyEligible(node, definition, property)).map(property => {
      const value = own(node.data.properties, property) as Scalar;
      return {property, valueLiteral: Object.is(value, -0) ? "-0" : JSON.stringify(value)};
    });
    const ports = node.data.ports.flatMap((port, portIndex) => typeof port.id === "string" && portEligible(node, definition, portIndex, port.id) ? [{portIndex, portId: port.id, value: String(port.name)}] : []);
    return [{sourceIndex: node.sourceIndex, properties, ports}];
  })};
}
const at = (span: JsonValueSpan | undefined, key: string | number) => typeof key === "number" ? span?.items?.[key] : span?.members?.get(key);
const pointer = (key: string) => "/" + key.replaceAll("~", "~0").replaceAll("/", "~1");
const errorLocation = (error: ErrorObject) => [error.instancePath, error.schemaPath, error.keyword].map(part => `${part.length}:${part}`).join("");
function literalLength(value: Scalar): number {
  if (typeof value !== "string") return Object.is(value, -0) ? 2 : JSON.stringify(value).length;
  if (value.length > JSON_SPAN_LIMITS.sourceLength) return Infinity;
  let length = 2;
  for (let i = 0; i < value.length; i++) {
    const code = value.charCodeAt(i);
    if (code === 34 || code === 92 || [8, 9, 10, 12, 13].includes(code)) length += 2;
    else if (code < 32) length += 6;
    else if (code >= 0xd800 && code <= 0xdbff && value.charCodeAt(i + 1) >= 0xdc00 && value.charCodeAt(i + 1) <= 0xdfff) { length += 2; i++; }
    else length += code >= 0xd800 && code <= 0xdfff ? 6 : 1;
    if (length > JSON_SPAN_LIMITS.sourceLength) return Infinity;
  }
  return length;
}

function propertyContractFailure(after: ReadDocument, message: string): EditFailure {
  return failure("PROPERTY_CONTRACT", message,
    Object.freeze([...after.diagnostics, Object.freeze({ code: "PROPERTY_CONTRACT", severity: "error" as const, message, path: "" })]));
}

function checkEditedPropertyContracts(
  before: ReadDocument,
  after: ReadDocument,
  registry: PluginRegistry,
  editedProperties: ReadonlyMap<number, ReadonlySet<string>>,
): EditFailure | undefined {
  for (const [sourceIndex, names] of editedProperties) {
    const node = before.nodes[sourceIndex];
    try {
      const schema = registry.getNode(node.typeId, node.nodeDefinitionVersion)!.declaration.propertiesSchema;
      const validate = compileNodePropertiesSchema(schema);
      const original = evaluateNodeProperties(validate, node.data.properties);
      const changed = evaluateNodeProperties(validate, after.nodes[sourceIndex].data.properties);
      if (original.status !== "evaluated" || changed.status !== "evaluated") return propertyContractFailure(after, "Property contract could not safely evaluate");
      const previous = new Map<string, ErrorObject[]>();
      for (const error of original.errors) {
        const key = errorLocation(error), group = previous.get(key) ?? [];
        group.push(error); previous.set(key, group);
      }
      if (changed.errors.some(error => !previous.get(errorLocation(error))?.some(old => isDeepStrictEqual(old.params, error.params)) ||
        (error.instancePath === "" && ["const", "enum", "not", "oneOf", "false schema"].includes(error.keyword)) || [...names].some(name => {
        const path = pointer(name);
        return error.instancePath === path || error.instancePath.startsWith(path + "/") ||
          (error.instancePath === "" && [error.params.missingProperty, error.params.additionalProperty, error.params.unevaluatedProperty, error.params.propertyName, error.params.property].includes(name));
      }))) return propertyContractFailure(after, "Edit introduces or retains a targeted property contract failure");
    } catch { return propertyContractFailure(after, "Property contract could not safely evaluate"); }
  }
  return undefined;
}

function prepareScalarEdits(sourceText: string, edits: readonly BlueprintScalarEdit[], registry: PluginRegistry): BlueprintEditPreparationResult {
  const snapshot = registry.snapshot();
  if (typeof sourceText !== "string") return failure("SOURCE_REJECTED", "Source text must be a string");
  if (sourceText.length > JSON_SPAN_LIMITS.sourceLength) return failure("RESOURCE_LIMIT", "Source text exceeds the length limit");
  if (sourceText.startsWith("﻿") || Buffer.from(sourceText, "utf8").toString("utf8") !== sourceText) return failure("ENCODING_INVALID", "Source text must be lossless UTF-8 without a BOM");
  if (!Array.isArray(edits) || edits.length === 0) return failure("INVALID_EDIT", "At least one explicit edit is required");
  if (edits.length > 256) return failure("RESOURCE_LIMIT", "At most 256 edits are supported");
  let index: JsonValueSpan;
  try { index = indexJsonValueSpans(sourceText); }
  catch (error) { return failure(error instanceof JsonSpanError && error.code !== "JSON_PARSE_ERROR" ? error.code : "SOURCE_REJECTED", "Source cannot be indexed safely"); }
  const before = readBlueprintDocument(sourceText, registry);
  if (before.status !== "read") return failure("SOURCE_REJECTED", "Source does not satisfy Blueprint v2", before.diagnostics);
  const replacements: { span: JsonValueSpan; value: Scalar; length: number }[] = [];
  const editedProperties = new Map<number, Set<string>>();
  for (const edit of edits) {
    if (!edit || typeof edit !== "object" || !scalar(edit.value)) return failure("INVALID_EDIT", "Edits require finite JSON scalar values");
    let target: JsonValueSpan | undefined;
    if (edit.kind === "project-name") {
      if (typeof edit.value !== "string") return failure("INVALID_EDIT", "Project name must be a string");
      target = at(index, "projectName");
    } else if (edit.kind === "node-property" || edit.kind === "port-name") {
      if (!Number.isSafeInteger(edit.sourceIndex) || edit.sourceIndex < 0) return failure("INVALID_EDIT", "A source array index is required");
      const node = before.nodes[edit.sourceIndex];
      if (node?.kind !== "known") return failure("TARGET_UNAVAILABLE", "Only a current KnownNode can be edited");
      const definition = registry.getNode(node.typeId, node.nodeDefinitionVersion)!.declaration;
      const nodeSpan = at(at(index, "nodes"), edit.sourceIndex);
      if (edit.kind === "node-property") {
        // Ajv's existing P0.3 compiler deliberately omits this key from properties.
        // It cannot certify even a valid-looking replacement; preserve it as opaque data.
        if (edit.property === "__proto__") return failure("PROPERTY_CONTRACT", "The existing property evaluator cannot certify __proto__ edits");
        if (typeof edit.property !== "string" || !propertyEligible(node, definition, edit.property)) return failure("TARGET_UNAVAILABLE", "Property must already be a directly declared scalar member");
        target = at(at(nodeSpan, "properties"), edit.property);
        const names = editedProperties.get(edit.sourceIndex) ?? new Set<string>();
        names.add(edit.property); editedProperties.set(edit.sourceIndex, names);
      } else {
        if (typeof edit.value !== "string" || typeof edit.portId !== "string" || !Number.isSafeInteger(edit.portIndex) || edit.portIndex < 0) return failure("INVALID_EDIT", "Port name requires an exact index and ID");
        if (!portEligible(node, definition, edit.portIndex, edit.portId)) return failure("TARGET_UNAVAILABLE", "Port requires a unique static declaration at the supplied position");
        target = at(at(at(nodeSpan, "ports"), edit.portIndex), "name");
      }
    } else return failure("INVALID_EDIT", "Unsupported edit kind");
    if (!target || target.kind !== "scalar") return failure("TARGET_UNAVAILABLE", "Target scalar was not found");
    const length = literalLength(edit.value);
    if (length > JSON_SPAN_LIMITS.sourceLength) return failure("RESOURCE_LIMIT", "Replacement exceeds the source length limit");
    replacements.push({ span: target, value: edit.value, length });
  }
  replacements.sort((a, b) => b.span.start - a.span.start);
  let boundary = sourceText.length, candidateLength = sourceText.length;
  for (const { span, length } of replacements) {
    if (span.end > boundary) return failure("OVERLAPPING_EDITS", "Repeated or overlapping edits are not supported");
    candidateLength += length - (span.end - span.start);
    boundary = span.start;
  }
  if (candidateLength > JSON_SPAN_LIMITS.sourceLength) return failure("RESOURCE_LIMIT", "Candidate exceeds the length limit");
  const pieces: string[] = [];
  boundary = sourceText.length;
  for (const { span, value } of replacements) {
    pieces.push(sourceText.slice(span.end, boundary), Object.is(value, -0) ? "-0" : JSON.stringify(value));
    boundary = span.start;
  }
  pieces.push(sourceText.slice(0, boundary));
  const candidate = pieces.reverse().join("");
  const after = readBlueprintDocument(candidate, registry);
  if (after.status !== "read") return failure("CANDIDATE_REJECTED", "Edited document does not satisfy Blueprint v2", after.diagnostics);
  const contractFailure = checkEditedPropertyContracts(before, after, registry, editedProperties);
  if (contractFailure) return contractFailure;
  if (registry.snapshot() !== snapshot) return failure("REGISTRY_CHANGED", "Registry authority changed during preparation");
  return Object.freeze({ status: "prepared", sourceText: candidate, readResult: after, diagnostics: after.diagnostics, canGenerate: false });
}

interface OrderedState {
  readonly text: string;
  readonly read: ReadDocument;
  readonly nodeTokens: readonly string[];
  readonly tokenCounter: number;
  readonly touchedScalarTargets: Set<string>;
}
interface DocumentShape {
  readonly units: readonly Readonly<{ id: string; targetId: string; pluginId: string }>[];
  readonly pluginLocks: readonly Readonly<{ pluginId: string; package: string; version: string; sha256: string; pluginApiVersion: string }>[];
  readonly nodes: readonly Readonly<{ id: string; unitId: string; typeId: string }>[];
  readonly edges: readonly Readonly<{ id: string; source: Record<string, unknown>; target: Record<string, unknown> }>[];
  readonly channels: readonly Readonly<{ source: Record<string, unknown>; target: Record<string, unknown> }>[];
  readonly driverBindings: readonly Readonly<{ id?: unknown; unitId?: unknown }>[];
}
const documentOf = (read: ReadDocument): DocumentShape => read.document as unknown as DocumentShape;
type StepResult =
  | { readonly ok: true; readonly text: string; readonly read: ReadDocument; readonly nodeTokens: readonly string[]; readonly tokenCounter: number }
  | { readonly ok: false; readonly failure: EditFailure };

function requireSingleUnit(read: ReadDocument): EditFailure | undefined {
  if (documentOf(read).units.length !== 1) {
    return failure("TARGET_UNAVAILABLE", "Topology edits support a single-unit Blueprint only");
  }
  return undefined;
}

function applyOrderedScalarStep(state: OrderedState, index: JsonValueSpan, edit: BlueprintScalarEdit, registry: PluginRegistry): StepResult {
  if (!scalar(edit.value)) return { ok: false, failure: failure("INVALID_EDIT", "Edits require finite JSON scalar values") };
  let target: JsonValueSpan | undefined;
  let targetKey: string | undefined;
  let editedProperty: { sourceIndex: number; property: string } | undefined;
  if (edit.kind === "project-name") {
    if (typeof edit.value !== "string") return { ok: false, failure: failure("INVALID_EDIT", "Project name must be a string") };
    targetKey = "project-name";
    target = at(index, "projectName");
  } else if (edit.kind === "node-property" || edit.kind === "port-name") {
    if (!Number.isSafeInteger(edit.sourceIndex) || edit.sourceIndex < 0) return { ok: false, failure: failure("INVALID_EDIT", "A source array index is required") };
    const node = state.read.nodes[edit.sourceIndex];
    if (node?.kind !== "known") return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Only a current KnownNode can be edited") };
    const definition = registry.getNode(node.typeId, node.nodeDefinitionVersion)!.declaration;
    const nodeSpan = at(at(index, "nodes"), edit.sourceIndex);
    const token = state.nodeTokens[edit.sourceIndex] ?? `n${edit.sourceIndex}`;
    if (edit.kind === "node-property") {
      if (edit.property === "__proto__") return { ok: false, failure: failure("PROPERTY_CONTRACT", "The existing property evaluator cannot certify __proto__ edits") };
      if (typeof edit.property !== "string" || !propertyEligible(node, definition, edit.property)) return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Property must already be a directly declared scalar member") };
      targetKey = `${token}:property:${edit.property}`;
      target = at(at(nodeSpan, "properties"), edit.property);
      editedProperty = { sourceIndex: edit.sourceIndex, property: edit.property };
    } else {
      if (typeof edit.value !== "string" || typeof edit.portId !== "string" || !Number.isSafeInteger(edit.portIndex) || edit.portIndex < 0) return { ok: false, failure: failure("INVALID_EDIT", "Port name requires an exact index and ID") };
      if (!portEligible(node, definition, edit.portIndex, edit.portId)) return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Port requires a unique static declaration at the supplied position") };
      targetKey = `${token}:port:${edit.portIndex}`;
      target = at(at(at(nodeSpan, "ports"), edit.portIndex), "name");
    }
  } else return { ok: false, failure: failure("INVALID_EDIT", "Unsupported edit kind") };
  if (targetKey && state.touchedScalarTargets.has(targetKey)) {
    return { ok: false, failure: failure("OVERLAPPING_EDITS", "Repeated or overlapping edits are not supported") };
  }
  if (!target || target.kind !== "scalar") return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Target scalar was not found") };
  const length = literalLength(edit.value);
  if (length > JSON_SPAN_LIMITS.sourceLength) return { ok: false, failure: failure("RESOURCE_LIMIT", "Replacement exceeds the source length limit") };
  if (state.text.length + length - (target.end - target.start) > JSON_SPAN_LIMITS.sourceLength) {
    return { ok: false, failure: failure("RESOURCE_LIMIT", "Candidate exceeds the length limit") };
  }
  const nextText = applyTextRanges(state.text, [{ start: target.start, end: target.end, text: Object.is(edit.value, -0) ? "-0" : JSON.stringify(edit.value) }]);
  const after = readBlueprintDocument(nextText, registry);
  if (after.status !== "read") return { ok: false, failure: failure("CANDIDATE_REJECTED", "Edited document does not satisfy Blueprint v2", after.diagnostics) };
  if (editedProperty) {
    const contractFailure = checkEditedPropertyContracts(state.read, after, registry,
      new Map([[editedProperty.sourceIndex, new Set([editedProperty.property])]]));
    if (contractFailure) return { ok: false, failure: contractFailure };
  }
  if (targetKey) state.touchedScalarTargets.add(targetKey);
  return { ok: true, text: nextText, read: after, nodeTokens: state.nodeTokens, tokenCounter: state.tokenCounter };
}

function requiredPluginClosure(registry: PluginRegistry, initial: readonly string[]): Set<string> {
  const result = new Set<string>();
  const pending = [...initial];
  while (pending.length) {
    const pluginId = pending.pop()!;
    if (result.has(pluginId)) continue;
    result.add(pluginId);
    const plugin = registry.getPlugin(pluginId);
    if (!plugin) continue;
    for (const dependency of plugin.descriptor.manifest.dependencies) {
      if (!result.has(dependency.pluginId)) pending.push(dependency.pluginId);
    }
  }
  return result;
}

function lockMatchesTrusted(
  documentLocks: readonly Readonly<{ pluginId: string; package: string; version: string; sha256: string; pluginApiVersion: string }>[],
  pluginId: string,
  registry: PluginRegistry,
): boolean {
  const plugin = registry.getPlugin(pluginId);
  if (!plugin) return false;
  const matching = documentLocks.filter(lock => lock.pluginId === pluginId);
  if (matching.length !== 1) return false;
  const lock = matching[0], trusted = plugin.lock;
  return (["pluginId", "package", "version", "sha256", "pluginApiVersion"] as const).every(field => lock[field] === trusted[field]);
}

function applyAddNodeStep(state: OrderedState, index: JsonValueSpan, edit: Extract<BlueprintTopologyEdit, { kind: "add-node" }>, registry: PluginRegistry): StepResult {
  if (typeof edit.nodeId !== "string" || !edit.nodeId || typeof edit.typeId !== "string" || !edit.typeId ||
    typeof edit.unitId !== "string" || !edit.unitId) {
    return { ok: false, failure: failure("INVALID_EDIT", "Added node requires non-empty nodeId, typeId and unitId") };
  }
  let provided: Record<string, unknown> = {};
  const rawProperties = own(edit, "properties");
  if (rawProperties !== undefined) {
    if (!isPlainJsonObject(rawProperties)) return { ok: false, failure: failure("INVALID_EDIT", "Added node properties must be a JSON object") };
    try {
      provided = copyTopologyJson(rawProperties) as Record<string, unknown>;
    } catch (error) { return { ok: false, failure: topologyFailure(error) }; }
  }
  const unitFailure = requireSingleUnit(state.read);
  if (unitFailure) return { ok: false, failure: unitFailure };
  const document = documentOf(state.read);
  const unit = document.units[0];
  if (unit.id !== edit.unitId) return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Added node Unit is unavailable") };
  if (document.nodes.some(node => node.id === edit.nodeId)) {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Added node ID is already present") };
  }
  const definitions = registry.snapshot().nodes.filter(node => node.declaration.typeId === edit.typeId);
  if (definitions.length !== 1) {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", definitions.length === 0 ? "Node definition is unavailable" : "Node type is ambiguous") };
  }
  const registered = definitions[0];
  const plugin = registry.getPlugin(registered.pluginId);
  if (!plugin) return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Node provider is unavailable") };
  if (!lockMatchesTrusted(document.pluginLocks, registered.pluginId, registry)) {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Added node requires an exact trusted provider lock") };
  }
  const targetPolicy = registry.getTarget(unit.targetId);
  const requiredProviders = requiredPluginClosure(registry, [
    registered.pluginId, unit.pluginId, ...(targetPolicy ? [targetPolicy.pluginId] : []),
  ]);
  const dependencyLocksComplete = [...requiredProviders].every(pluginId => lockMatchesTrusted(document.pluginLocks, pluginId, registry));
  const definition = registered.declaration;
  let defaults: Record<string, unknown>;
  try {
    defaults = declaredPropertyDefaults(definition.propertiesSchema);
  } catch (error) { return { ok: false, failure: topologyFailure(error) }; }
  const properties = mergeNodeProperties(defaults, provided);
  const ports = declaredStaticPorts(definition);
  const nodeObject = {
    id: edit.nodeId,
    unitId: edit.unitId,
    typeId: definition.typeId,
    nodeDefinitionVersion: definition.nodeDefinitionVersion,
    properties,
    ports,
  };
  let nodeText: string;
  try { nodeText = serializeTopologyJson(nodeObject); }
  catch (error) { return { ok: false, failure: topologyFailure(error) }; }
  const nodesSpan = at(index, "nodes");
  if (!nodesSpan) return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Nodes collection is unavailable") };
  let elementRange: TextRange;
  try { elementRange = appendArrayItemRange(state.text, nodesSpan, nodeText); }
  catch (error) { return { ok: false, failure: topologyFailure(error) }; }
  const nextText = applyTextRanges(state.text, [elementRange]);
  if (nextText.length > JSON_SPAN_LIMITS.sourceLength) return { ok: false, failure: failure("RESOURCE_LIMIT", "Candidate exceeds the length limit") };
  const after = readBlueprintDocument(nextText, registry);
  if (after.status !== "read") return { ok: false, failure: failure("CANDIDATE_REJECTED", "Edited document does not satisfy Blueprint v2", after.diagnostics) };
  const newIndex = document.nodes.length;
  const newNode = after.nodes[newIndex];
  let propertiesValid = false;
  try {
    const validate = compileNodePropertiesSchema(definition.propertiesSchema);
    const evaluation = evaluateNodeProperties(validate, properties);
    propertiesValid = evaluation.status === "evaluated" && evaluation.valid;
  } catch { propertiesValid = false; }
  if (!propertiesValid) {
    const message = "Added node properties do not satisfy the declared schema";
    return { ok: false, failure: failure("PROPERTY_CONTRACT", message, Object.freeze([
      ...after.diagnostics,
      Object.freeze({ code: "PROPERTY_CONTRACT", severity: "error" as const, message, path: `/nodes/${newIndex}/properties`, nodeId: edit.nodeId }),
    ])) };
  }
  if (!newNode || newNode.kind !== "known") {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Added node is not a KnownNode", after.diagnostics) };
  }
  const blocking = after.diagnostics.filter(diagnostic =>
    (diagnostic.nodeId === edit.nodeId || diagnostic.path === `/nodes/${newIndex}` || diagnostic.path.startsWith(`/nodes/${newIndex}/`)) &&
    diagnostic.code !== "PORT_CARDINALITY");
  const dependencyDiagnostics = after.diagnostics.filter(diagnostic =>
    diagnostic.code === "DEPENDENCY_LOCK_MISSING" && diagnostic.pluginId !== undefined && requiredProviders.has(diagnostic.pluginId));
  if (blocking.length) {
    return { ok: false, failure: failure("CANDIDATE_REJECTED", "Added node violates the Blueprint contract", after.diagnostics) };
  }
  if (!dependencyLocksComplete || dependencyDiagnostics.length) {
    return { ok: false, failure: failure("CANDIDATE_REJECTED", "Added node provider/target dependency locks are incomplete", after.diagnostics) };
  }
  const token = `n${state.tokenCounter}`;
  return {
    ok: true, text: nextText, read: after,
    nodeTokens: [...state.nodeTokens, token], tokenCounter: state.tokenCounter + 1,
  };
}

function countPortConnections(read: ReadDocument, nodeId: string, portId: string): number {
  let count = 0;
  const matches = (endpoint: unknown): boolean => {
    if (!endpoint || typeof endpoint !== "object") return false;
    const record = endpoint as Record<string, unknown>;
    return record.nodeId === nodeId && record.portId === portId;
  };
  for (const edge of read.document.edges as readonly Record<string, unknown>[]) {
    if (matches(edge.source)) count++;
    if (matches(edge.target)) count++;
  }
  for (const channel of read.document.channels as readonly Record<string, unknown>[]) {
    if (matches(channel.source)) count++;
    if (matches(channel.target)) count++;
  }
  return count;
}

function applyAddEdgeStep(state: OrderedState, index: JsonValueSpan, edit: Extract<BlueprintTopologyEdit, { kind: "add-edge" }>, registry: PluginRegistry): StepResult {
  const from = own(edit, "from"), to = own(edit, "to");
  const fromNodeId = own(from, "nodeId"), fromPortId = own(from, "portId");
  const toNodeId = own(to, "nodeId"), toPortId = own(to, "portId");
  if (typeof edit.edgeId !== "string" || !edit.edgeId ||
    typeof fromNodeId !== "string" || !fromNodeId || typeof fromPortId !== "string" || !fromPortId ||
    typeof toNodeId !== "string" || !toNodeId || typeof toPortId !== "string" || !toPortId) {
    return { ok: false, failure: failure("INVALID_EDIT", "Added edge requires non-empty edgeId and endpoint identities") };
  }
  const unitFailure = requireSingleUnit(state.read);
  if (unitFailure) return { ok: false, failure: unitFailure };
  const currentEdges = documentOf(state.read).edges;
  if (currentEdges.some(edge => edge.id === edit.edgeId)) {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Added edge ID is already present") };
  }
  type DeclaredPortShape = Readonly<{ id: string; name: string; direction: string; kind: string; typeId: string; maxConnections?: number }>;
  type ResolvedEndpoint =
    | { readonly error: EditFailure }
    | { readonly node: ReadDocument["nodes"][number]; readonly port: Record<string, unknown>; readonly declaredPort: DeclaredPortShape };
  const resolveEndpoint = (nodeId: string, portId: string): ResolvedEndpoint => {
    const matchingNodes = state.read.nodes.filter(node => node.nodeId === nodeId);
    if (matchingNodes.length !== 1) return { error: failure("TARGET_UNAVAILABLE", "Endpoint node is missing or ambiguous") };
    const node = matchingNodes[0];
    if (node.kind !== "known") return { error: failure("TARGET_UNAVAILABLE", "Only a current KnownNode port can be connected") };
    const matchingPorts = node.data.ports.filter(port => port.id === portId);
    if (matchingPorts.length !== 1) return { error: failure("TARGET_UNAVAILABLE", "Endpoint port is missing or ambiguous") };
    const port = matchingPorts[0] as unknown as Record<string, unknown>;
    const definition = registry.getNode(node.typeId, node.nodeDefinitionVersion)!.declaration;
    const declaredPorts = definition.ports.filter(candidate => candidate.id === portId);
    if (declaredPorts.length !== 1) return { error: failure("TARGET_UNAVAILABLE", "Endpoint port is not a unique static declaration") };
    return { node, port, declaredPort: declaredPorts[0] as unknown as DeclaredPortShape };
  };
  const source = resolveEndpoint(fromNodeId, fromPortId);
  if ("error" in source) return { ok: false, failure: source.error };
  const target = resolveEndpoint(toNodeId, toPortId);
  if ("error" in target) return { ok: false, failure: target.error };
  if (typeof source.port.kind !== "string" || typeof source.port.direction !== "string" ||
    typeof target.port.kind !== "string" || typeof target.port.direction !== "string") {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Endpoint port contract is unavailable") };
  }
  const endpointContractMismatch = source.port.direction !== source.declaredPort.direction || source.port.kind !== source.declaredPort.kind ||
    source.port.typeId !== source.declaredPort.typeId || target.port.direction !== target.declaredPort.direction ||
    target.port.kind !== target.declaredPort.kind || target.port.typeId !== target.declaredPort.typeId;
  const edgeKind = source.port.kind as string;
  const edgeObject = {
    id: edit.edgeId,
    kind: edgeKind,
    source: { nodeId: fromNodeId, portId: fromPortId },
    target: { nodeId: toNodeId, portId: toPortId },
  };
  let edgeText: string;
  try { edgeText = serializeTopologyJson(edgeObject); }
  catch (error) { return { ok: false, failure: topologyFailure(error) }; }
  const edgesSpan = at(index, "edges");
  if (!edgesSpan) return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Edges collection is unavailable") };
  let range: TextRange;
  try { range = appendArrayItemRange(state.text, edgesSpan, edgeText); }
  catch (error) { return { ok: false, failure: topologyFailure(error) }; }
  const nextText = applyTextRanges(state.text, [range]);
  if (nextText.length > JSON_SPAN_LIMITS.sourceLength) return { ok: false, failure: failure("RESOURCE_LIMIT", "Candidate exceeds the length limit") };
  const after = readBlueprintDocument(nextText, registry);
  if (after.status !== "read") return { ok: false, failure: failure("CANDIDATE_REJECTED", "Edited document does not satisfy Blueprint v2", after.diagnostics) };
  const newEdgeIndex = currentEdges.length;
  const edgeCodes = new Set(["NODE_NOT_FOUND", "PORT_NOT_FOUND", "PORT_DIRECTION", "EDGE_KIND", "EDGE_CROSS_UNIT", "EDGE_TYPE"]);
  const edgeViolations = after.diagnostics.filter(diagnostic =>
    (diagnostic.edgeId === edit.edgeId || diagnostic.path === `/edges/${newEdgeIndex}` || diagnostic.path.startsWith(`/edges/${newEdgeIndex}/`)) &&
    edgeCodes.has(diagnostic.code));
  const portContractCodes = new Set(["NODE_PORT_CONTRACT", "NODE_PORT_UNKNOWN", "NODE_PORT_MISSING"]);
  const endpointContractViolations = after.diagnostics.filter(diagnostic =>
    portContractCodes.has(diagnostic.code) &&
    ((diagnostic.nodeId === fromNodeId && diagnostic.portId === fromPortId) ||
      (diagnostic.nodeId === toNodeId && diagnostic.portId === toPortId)));
  const cardinalityViolations: Diagnostic[] = [];
  for (const endpoint of [
    { nodeId: fromNodeId, portId: fromPortId, declared: source.declaredPort },
    { nodeId: toNodeId, portId: toPortId, declared: target.declaredPort },
  ]) {
    const max = (endpoint.declared as Readonly<{ maxConnections?: unknown }>).maxConnections;
    if (typeof max !== "number" || !Number.isSafeInteger(max) || max < 0) continue;
    if (countPortConnections(after, endpoint.nodeId, endpoint.portId) <= max) continue;
    const diagnostic = after.diagnostics.find(candidate => candidate.code === "PORT_CARDINALITY" &&
      candidate.nodeId === endpoint.nodeId && candidate.portId === endpoint.portId);
    if (diagnostic) cardinalityViolations.push(diagnostic);
  }
  if (endpointContractMismatch || edgeViolations.length || endpointContractViolations.length || cardinalityViolations.length) {
    return { ok: false, failure: failure("CANDIDATE_REJECTED", "Added edge violates the Blueprint connection contract", after.diagnostics) };
  }
  return { ok: true, text: nextText, read: after, nodeTokens: state.nodeTokens, tokenCounter: state.tokenCounter };
}

function applyRemoveNodeStep(state: OrderedState, index: JsonValueSpan, edit: Extract<BlueprintTopologyEdit, { kind: "remove-node" }>, registry: PluginRegistry): StepResult {
  if (typeof edit.nodeId !== "string" || !edit.nodeId || !Array.isArray(edit.edgeIds) ||
    edit.edgeIds.some(edgeId => typeof edgeId !== "string" || !edgeId)) {
    return { ok: false, failure: failure("INVALID_EDIT", "Removed node requires nodeId and string edgeIds") };
  }
  const suppliedIds = edit.edgeIds as readonly string[];
  if (new Set(suppliedIds).size !== suppliedIds.length) {
    return { ok: false, failure: failure("INVALID_EDIT", "Incident edge IDs must be duplicate-free") };
  }
  const unitFailure = requireSingleUnit(state.read);
  if (unitFailure) return { ok: false, failure: unitFailure };
  const matchingNodes = state.read.nodes.filter(node => node.nodeId === edit.nodeId);
  if (matchingNodes.length !== 1) return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Removed node is missing or ambiguous") };
  const node = matchingNodes[0];
  if (node.kind !== "known") return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Only a current KnownNode can be removed") };
  const document = state.read.document;
  const channelReferences = (document.channels as readonly Record<string, unknown>[]).filter(channel => {
    const source = channel.source && typeof channel.source === "object" ? channel.source as Record<string, unknown> : undefined;
    const target = channel.target && typeof channel.target === "object" ? channel.target as Record<string, unknown> : undefined;
    return source?.nodeId === edit.nodeId || target?.nodeId === edit.nodeId;
  });
  if (channelReferences.length) {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Removed node is referenced by a channel") };
  }
  if (documentOf(state.read).driverBindings.some(binding => binding.unitId === node.unitId)) {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Removed node Unit is referenced by driver bindings") };
  }
  const edges = document.edges as readonly Record<string, unknown>[];
  const incident = edges.map((edge, edgeIndex) => ({ edge, edgeIndex })).filter(({ edge }) => {
    const source = edge.source && typeof edge.source === "object" ? edge.source as Record<string, unknown> : undefined;
    const target = edge.target && typeof edge.target === "object" ? edge.target as Record<string, unknown> : undefined;
    return source?.nodeId === edit.nodeId || target?.nodeId === edit.nodeId;
  });
  const incidentIds = incident.map(({ edge }) => edge.id);
  if (incidentIds.some(edgeId => typeof edgeId !== "string") || new Set(incidentIds).size !== incidentIds.length) {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Incident edge identities are ambiguous") };
  }
  if (suppliedIds.length !== incidentIds.length || suppliedIds.some(edgeId => !incidentIds.includes(edgeId))) {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Exact current incident edge IDs are required") };
  }
  const nodesSpan = at(index, "nodes"), edgesSpan = at(index, "edges");
  if (!nodesSpan || !edgesSpan) return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Topology collections are unavailable") };
  let ranges: TextRange[];
  try {
    ranges = [
      ...arrayRemovalRanges(nodesSpan, [node.sourceIndex]),
      ...arrayRemovalRanges(edgesSpan, incident.map(({ edgeIndex }) => edgeIndex)),
    ];
  } catch (error) { return { ok: false, failure: topologyFailure(error) }; }
  const nextText = applyTextRanges(state.text, ranges);
  if (nextText.length > JSON_SPAN_LIMITS.sourceLength) return { ok: false, failure: failure("RESOURCE_LIMIT", "Candidate exceeds the length limit") };
  const after = readBlueprintDocument(nextText, registry);
  if (after.status !== "read") return { ok: false, failure: failure("CANDIDATE_REJECTED", "Edited document does not satisfy Blueprint v2", after.diagnostics) };
  const nodeTokens = [...state.nodeTokens];
  nodeTokens.splice(node.sourceIndex, 1);
  return { ok: true, text: nextText, read: after, nodeTokens, tokenCounter: state.tokenCounter };
}

function applyRemoveEdgeStep(state: OrderedState, index: JsonValueSpan, edit: Extract<BlueprintTopologyEdit, { kind: "remove-edge" }>, registry: PluginRegistry): StepResult {
  if (typeof edit.edgeId !== "string" || !edit.edgeId) {
    return { ok: false, failure: failure("INVALID_EDIT", "Removed edge requires a non-empty edgeId") };
  }
  const unitFailure = requireSingleUnit(state.read);
  if (unitFailure) return { ok: false, failure: unitFailure };
  const edges = state.read.document.edges as readonly Record<string, unknown>[];
  const matching = edges.map((edge, edgeIndex) => ({ edge, edgeIndex })).filter(({ edge }) => edge.id === edit.edgeId);
  if (matching.length !== 1) {
    return { ok: false, failure: failure("TARGET_UNAVAILABLE", matching.length === 0 ? "Removed edge is unavailable" : "Removed edge ID is ambiguous") };
  }
  for (const endpoint of [matching[0].edge.source, matching[0].edge.target]) {
    const endpointNodeId = endpoint && typeof endpoint === "object" ? (endpoint as Record<string, unknown>).nodeId : undefined;
    if (typeof endpointNodeId !== "string") continue;
    const matchingNodes = state.read.nodes.filter(node => node.nodeId === endpointNodeId);
    if (matchingNodes.length > 1 || (matchingNodes.length === 1 && matchingNodes[0].kind !== "known")) {
      return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Only edges between current KnownNodes can be edited") };
    }
  }
  const edgesSpan = at(index, "edges");
  if (!edgesSpan) return { ok: false, failure: failure("TARGET_UNAVAILABLE", "Edges collection is unavailable") };
  let ranges: TextRange[];
  try { ranges = arrayRemovalRanges(edgesSpan, [matching[0].edgeIndex]); }
  catch (error) { return { ok: false, failure: topologyFailure(error) }; }
  const nextText = applyTextRanges(state.text, ranges);
  if (nextText.length > JSON_SPAN_LIMITS.sourceLength) return { ok: false, failure: failure("RESOURCE_LIMIT", "Candidate exceeds the length limit") };
  const after = readBlueprintDocument(nextText, registry);
  if (after.status !== "read") return { ok: false, failure: failure("CANDIDATE_REJECTED", "Edited document does not satisfy Blueprint v2", after.diagnostics) };
  return { ok: true, text: nextText, read: after, nodeTokens: state.nodeTokens, tokenCounter: state.tokenCounter };
}

function prepareOrderedBlueprintEdits(sourceText: string, edits: readonly BlueprintEdit[], registry: PluginRegistry): BlueprintEditPreparationResult {
  const snapshot = registry.snapshot();
  if (typeof sourceText !== "string") return failure("SOURCE_REJECTED", "Source text must be a string");
  if (sourceText.length > JSON_SPAN_LIMITS.sourceLength) return failure("RESOURCE_LIMIT", "Source text exceeds the length limit");
  if (sourceText.startsWith("﻿") || Buffer.from(sourceText, "utf8").toString("utf8") !== sourceText) return failure("ENCODING_INVALID", "Source text must be lossless UTF-8 without a BOM");
  if (!Array.isArray(edits) || edits.length === 0) return failure("INVALID_EDIT", "At least one explicit edit is required");
  if (edits.length > 256) return failure("RESOURCE_LIMIT", "At most 256 edits are supported");
  let initialIndex: JsonValueSpan;
  try { initialIndex = indexJsonValueSpans(sourceText); }
  catch (error) { return failure(error instanceof JsonSpanError && error.code !== "JSON_PARSE_ERROR" ? error.code : "SOURCE_REJECTED", "Source cannot be indexed safely"); }
  const initial = readBlueprintDocument(sourceText, registry);
  if (initial.status !== "read") return failure("SOURCE_REJECTED", "Source does not satisfy Blueprint v2", initial.diagnostics);
  let state: OrderedState = {
    text: sourceText,
    read: initial,
    nodeTokens: initial.nodes.map((_, sourceIndex) => `n${sourceIndex}`),
    tokenCounter: initial.nodes.length,
    touchedScalarTargets: new Set<string>(),
  };
  let index: JsonValueSpan | undefined = initialIndex;
  for (const edit of edits) {
    if (!edit || typeof edit !== "object") return failure("INVALID_EDIT", "Edit must be an object");
    if (!index) {
      try { index = indexJsonValueSpans(state.text); }
      catch (error) { return failure(error instanceof JsonSpanError && error.code !== "JSON_PARSE_ERROR" ? error.code : "SOURCE_REJECTED", "Source cannot be indexed safely"); }
    }
    let result: StepResult;
    if (edit.kind === "project-name" || edit.kind === "node-property" || edit.kind === "port-name") {
      result = applyOrderedScalarStep(state, index, edit, registry);
    } else if (edit.kind === "add-node") result = applyAddNodeStep(state, index, edit, registry);
    else if (edit.kind === "remove-node") result = applyRemoveNodeStep(state, index, edit, registry);
    else if (edit.kind === "add-edge") result = applyAddEdgeStep(state, index, edit, registry);
    else if (edit.kind === "remove-edge") result = applyRemoveEdgeStep(state, index, edit, registry);
    else return failure("INVALID_EDIT", "Unsupported edit kind");
    if (!result.ok) return result.failure;
    state = {
      text: result.text,
      read: result.read,
      nodeTokens: result.nodeTokens,
      tokenCounter: result.tokenCounter,
      touchedScalarTargets: state.touchedScalarTargets,
    };
    index = undefined;
  }
  if (registry.snapshot() !== snapshot) return failure("REGISTRY_CHANGED", "Registry authority changed during preparation");
  const after = state.read;
  return Object.freeze({ status: "prepared", sourceText: state.text, readResult: after, diagnostics: after.diagnostics, canGenerate: false });
}

export function prepareBlueprintEdits(sourceText: string, edits: readonly BlueprintEdit[], registry: PluginRegistry): BlueprintEditPreparationResult {
  const scalarOnly = Array.isArray(edits) && edits.length > 0 && edits.every(edit =>
    edit && typeof edit === "object" &&
    (edit.kind === "project-name" || edit.kind === "node-property" || edit.kind === "port-name"));
  if (scalarOnly) return prepareScalarEdits(sourceText, edits as readonly BlueprintScalarEdit[], registry);
  return prepareOrderedBlueprintEdits(sourceText, edits, registry);
}

function captureNestedEdit(edit: BlueprintEdit): BlueprintEdit {
  if (!edit || typeof edit !== "object") return edit;
  if (edit.kind === "add-node") {
    const captured: Record<string, unknown> = { kind: "add-node", nodeId: edit.nodeId, typeId: edit.typeId, unitId: edit.unitId };
    if (Object.prototype.hasOwnProperty.call(edit, "properties") && edit.properties !== undefined) {
      captured.properties = copyTopologyJson(edit.properties);
    }
    return captured as unknown as BlueprintEdit;
  }
  if (edit.kind === "remove-node") {
    return { kind: "remove-node", nodeId: edit.nodeId, edgeIds: Array.isArray(edit.edgeIds) ? [...edit.edgeIds] : edit.edgeIds };
  }
  if (edit.kind === "add-edge") {
    const from = edit.from && typeof edit.from === "object" ? { nodeId: edit.from.nodeId, portId: edit.from.portId } : edit.from;
    const to = edit.to && typeof edit.to === "object" ? { nodeId: edit.to.nodeId, portId: edit.to.portId } : edit.to;
    return { kind: "add-edge", edgeId: edit.edgeId, from, to };
  }
  return { ...edit };
}

/** Re-authorizes against current metadata; the Store alone owns the filesystem transaction. */
export async function saveEditedBlueprintDocument(request: BlueprintEditedDocumentSaveRequest, registry: PluginRegistry): Promise<BlueprintEditedDocumentSaveResult> {
  const { directory, sourceText, expectedSha256, edits: requestedEdits } = request;
  // All edit data is captured before handing control to any asynchronous operation.
  if (Array.isArray(requestedEdits) && requestedEdits.length > 256) {
    return Object.freeze({ ...failure("RESOURCE_LIMIT", "At most 256 edits are supported"), writeState: "not-written" });
  }
  let edits: readonly BlueprintEdit[];
  try {
    edits = Array.isArray(requestedEdits) ? requestedEdits.map(captureNestedEdit) : requestedEdits;
  } catch (error) {
    return Object.freeze({ ...topologyFailure(error), writeState: "not-written" });
  }
  const prepared = prepareBlueprintEdits(sourceText, edits, registry);
  if (prepared.status === "failed") return Object.freeze({ ...prepared, writeState: "not-written" });
  if (typeof expectedSha256 !== "string" || !/^[a-f0-9]{64}$/i.test(expectedSha256)) {
    return Object.freeze({ status: "failed", code: "INVALID_REQUEST", message: "An original SHA-256 baseline is required", writeState: "not-written", canGenerate: false });
  }
  if (createHash("sha256").update(sourceText, "utf8").digest("hex") !== expectedSha256.toLowerCase()) {
    return Object.freeze({ status: "failed", code: "CONFLICT", message: "Original source text does not match the supplied baseline", writeState: "not-written", canGenerate: false });
  }
  return saveBlueprintDocument({ directory, sourceText: prepared.sourceText, mode: "overwrite", expectedSha256, expectedRegistrySnapshot: registry.snapshot() }, registry);
}
