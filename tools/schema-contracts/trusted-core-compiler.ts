import { createHash } from "node:crypto";
import type { PluginRegistry } from "./plugin-registry.js";
import type { Diagnostic, PluginLock } from "./semantic-validator.js";

export const CORE_IR_VERSION = "1.0-draft";

export type Json = null | boolean | number | string | readonly Json[] | { readonly [key: string]: Json };

export type TrustedResult<T> =
  | { readonly ok: true; readonly value: T }
  | { readonly ok: false; readonly diagnostics: readonly Diagnostic[] };

export interface Port {
  readonly id: string;
  readonly name: string;
  readonly direction: "in" | "out";
  readonly kind: "control" | "data" | "event";
  readonly typeId: string;
  readonly [key: string]: unknown;
}

export interface Endpoint {
  readonly nodeId: string;
  readonly portId: string;
  readonly [key: string]: unknown;
}

export interface Edge {
  readonly id: string;
  readonly kind: Port["kind"];
  readonly source: Endpoint;
  readonly target: Endpoint;
  readonly [key: string]: unknown;
}

export interface Node {
  readonly id: string;
  readonly unitId: string;
  readonly typeId: string;
  readonly nodeDefinitionVersion: string;
  readonly properties: Json;
  readonly ports: readonly Port[];
  readonly [key: string]: unknown;
}

export interface BuildUnit {
  readonly id: string;
  readonly targetId: string;
  readonly pluginId: string;
  readonly settings: Json;
  readonly [key: string]: unknown;
}

export interface DriverBindingRef {
  readonly id: string;
  readonly unitId: string;
  readonly sha256: string;
  readonly [key: string]: unknown;
}

export interface ChannelEndpoint extends Endpoint {
  readonly unitId: string;
}

export interface Channel {
  readonly id: string;
  readonly source: ChannelEndpoint;
  readonly target: ChannelEndpoint;
  readonly wireSchema: { readonly typeId: string; readonly schema: Json; readonly [key: string]: unknown };
  readonly bridge: {
    readonly pluginId: string;
    readonly version: string;
    readonly configuration: Json;
    readonly endpointDriverBindingIds?: {
      readonly source?: readonly string[];
      readonly target?: readonly string[];
      readonly [key: string]: unknown;
    };
    readonly [key: string]: unknown;
  };
  readonly [key: string]: unknown;
}

export interface ChannelEndpointContract {
  readonly targetId: string;
  readonly kind: Port["kind"];
  readonly typeId: string;
}

export interface ChannelBoundary {
  readonly id: string;
  readonly channel: Channel;
  readonly sourceContract: ChannelEndpointContract;
  readonly targetContract: ChannelEndpointContract;
}

export interface CoreGraphIR {
  readonly coreIrVersion: string;
  readonly coreIrSha256: string;
  readonly projectId: string;
  readonly units: readonly BuildUnit[];
  readonly nodes: readonly Node[];
  readonly edges: readonly Edge[];
  readonly channels: readonly Channel[];
  readonly pluginLocks: readonly PluginLock[];
  readonly driverBindingRefs: readonly DriverBindingRef[];
}

export interface UnitCoreIR {
  readonly coreIrVersion: string;
  readonly coreIrSha256: string;
  readonly unitIrSha256: string;
  readonly unit: BuildUnit;
  readonly sourceUnitCount: number;
  readonly nodes: readonly Node[];
  readonly edges: readonly Edge[];
  readonly channelBoundaries: readonly ChannelBoundary[];
  readonly pluginLocks: readonly PluginLock[];
  readonly driverBindingRefs: readonly DriverBindingRef[];
}

// Parsed JSON view of the schema-v2 record arrays the compiler consumes.
interface DriverBinding {
  readonly id: string;
  readonly unitId: string;
  readonly mode: "Snapshot" | "Reference";
  readonly interfaceContract: Json;
  readonly files: readonly { readonly path: string; readonly sha256: string }[];
}

interface BlueprintDocumentView {
  readonly projectId: string;
  readonly units: readonly BuildUnit[];
  readonly nodes: readonly Node[];
  readonly edges: readonly Edge[];
  readonly channels: readonly Channel[];
  readonly pluginLocks: readonly PluginLock[];
  readonly driverBindings: readonly DriverBinding[];
}

const supportedDocumentKeys = new Set([
  "schemaVersion", "projectId", "projectName", "units", "nodes", "edges",
  "channels", "pluginLocks", "driverBindings", "extensions",
  "layout", "zoom", "selection", "selected",
]);

const compare = (a: string, b: string): number => (a < b ? -1 : a > b ? 1 : 0);

function sortById<T extends { readonly id: string }>(items: readonly T[]): T[] {
  return [...items].sort((a, b) => compare(a.id, b.id));
}

function sortByPluginId(items: readonly PluginLock[]): PluginLock[] {
  return [...items].sort((a, b) => compare(a.pluginId, b.pluginId));
}

function hasOnlyFiniteNumbers(value: unknown): boolean {
  const pending = [value];
  while (pending.length) {
    const current = pending.pop();
    if (typeof current === "number" && !Number.isFinite(current)) return false;
    if (current !== null && typeof current === "object") {
      for (const child of Object.values(current)) pending.push(child);
    }
  }
  return true;
}

// Hash JSON tokens in canonical order. An explicit stack handles nested opaque metadata.
function semanticHash(value: unknown): string {
  const hash = createHash("sha256");
  const pending: (string | { value: unknown })[] = [{ value }];
  while (pending.length) {
    const token = pending.pop()!;
    if (typeof token === "string") {
      hash.update(token, "utf8");
      continue;
    }
    const current = token.value;
    if (Array.isArray(current)) {
      hash.update("[");
      pending.push("]");
      for (let i = current.length - 1; i >= 0; --i) {
        pending.push({ value: current[i] });
        if (i > 0) pending.push(",");
      }
    } else if (current !== null && typeof current === "object") {
      const record = current as Record<string, unknown>;
      const keys = Object.keys(record).sort(compare);
      hash.update("{");
      pending.push("}");
      for (let i = keys.length - 1; i >= 0; --i) {
        const key = keys[i];
        pending.push({ value: record[key] }, `${JSON.stringify(key)}:`);
        if (i > 0) pending.push(",");
      }
    } else {
      hash.update(JSON.stringify(current), "utf8");
    }
  }
  return hash.digest("hex");
}

function normalizeChannel(channel: Channel): Channel {
  const ids = channel.bridge.endpointDriverBindingIds;
  if (!ids) return channel;
  return {
    ...channel,
    bridge: {
      ...channel.bridge,
      endpointDriverBindingIds: {
        ...ids,
        ...(ids.source && { source: [...ids.source].sort(compare) }),
        ...(ids.target && { target: [...ids.target].sort(compare) }),
      },
    },
  };
}

function projectChannelBoundaries(core: CoreGraphIR, unitId: string): ChannelBoundary[] {
  const channels = core.channels.filter(channel => channel.source.unitId === unitId || channel.target.unitId === unitId);
  if (channels.length === 0) return [];

  const unitsById = new Map(core.units.map(unit => [unit.id, unit]));
  const nodesById = new Map(core.nodes.map(node => [node.id, node]));
  function endpointContract(endpoint: ChannelEndpoint): ChannelEndpointContract {
    // Registry validation guarantees that these endpoint references resolve uniquely.
    const { targetId } = unitsById.get(endpoint.unitId)!;
    const { kind, typeId } = nodesById.get(endpoint.nodeId)!.ports.find(port => port.id === endpoint.portId)!;
    return { targetId, kind, typeId };
  }

  return channels.map(channel => ({
    id: channel.id,
    channel,
    sourceContract: endpointContract(channel.source),
    targetContract: endpointContract(channel.target),
  }));
}

function deepFreeze<T>(value: T): T {
  const stack: unknown[] = [value];
  while (stack.length > 0) {
    const current = stack.pop();
    if (current && typeof current === "object" && !Object.isFrozen(current)) {
      Object.freeze(current);
      for (const child of Object.values(current)) stack.push(child);
    }
  }
  return value;
}

function diagnostic(
  code: string,
  message: string,
  path = "",
  location: Partial<Omit<Diagnostic, "code" | "severity" | "message" | "path">> = {},
): Diagnostic {
  return { code, severity: "error", message, path, ...location };
}

const failure = (diagnostics: readonly Diagnostic[]) => deepFreeze({ ok: false as const, diagnostics });

// Provenance of genuine compiler outputs. A hash alone cannot certify that a
// value came from this compiler, so each published projection is tracked by
// object identity after being recursively frozen.
const coreProjections = new WeakMap<CoreGraphIR, ReadonlyMap<string, readonly string[]>>();
const unitProjections = new WeakSet<object>();

/**
 * Trusted platform compiler: schema-v2 text -> CoreGraphIR -> UnitCoreIR.
 * Produces only recursively frozen, identity-tracked projections. This is not
 * a plugin extension point; it never lowers to any target and knows no Qt.
 */
export class TrustedCoreCompiler {
  static normalize(sourceText: string, registry: PluginRegistry): TrustedResult<CoreGraphIR> {
    let parsed: unknown;
    try {
      parsed = JSON.parse(sourceText);
    } catch {
      return failure([diagnostic("JSON_PARSE_ERROR", "Invalid JSON text")]);
    }
    if (
      parsed !== null &&
      typeof parsed === "object" &&
      !Array.isArray(parsed) &&
      "schemaVersion" in parsed &&
      typeof (parsed as Record<string, unknown>).schemaVersion === "number" &&
      (parsed as Record<string, unknown>).schemaVersion !== 2
    ) {
      return failure([diagnostic("SCHEMA_VERSION_UNSUPPORTED", "Only Blueprint schema version 2 is supported", "/schemaVersion")]);
    }
    const diagnostics = registry.validate(parsed);
    if (diagnostics.length > 0) return failure(diagnostics);

    const document = parsed as BlueprintDocumentView;
    const extraKeys = Object.keys(document).filter(key => !supportedDocumentKeys.has(key)).sort(compare);
    if (extraKeys.length > 0) {
      return failure(extraKeys.map(key => diagnostic(
        "CORE_DOCUMENT_FIELD_UNSUPPORTED",
        `Unsupported Blueprint document field '${key}'`,
        "/" + key.replaceAll("~", "~0").replaceAll("/", "~1"),
      )));
    }

    const { projectId, units, nodes, edges, channels, pluginLocks, driverBindings } = document;
    if (!hasOnlyFiniteNumbers({ units, nodes, edges, channels, pluginLocks, driverBindings })) {
      return failure([diagnostic("CORE_NUMBER_OUT_OF_RANGE", "Blueprint semantic fields contain a number outside the finite JSON number range")]);
    }
    const driverBindingRefs = sortById<DriverBindingRef>(
      driverBindings.map(binding => ({
        id: binding.id,
        unitId: binding.unitId,
        sha256: semanticHash(binding),
      })),
    );
    const fields = {
      coreIrVersion: CORE_IR_VERSION,
      projectId,
      units: sortById(units),
      nodes: sortById(nodes),
      edges: sortById(edges),
      channels: sortById(channels).map(normalizeChannel),
      pluginLocks: sortByPluginId(pluginLocks),
      driverBindingRefs,
    };
    const value = deepFreeze({ ...fields, coreIrSha256: semanticHash(fields) });
    const dependencies = new Map(registry.snapshot().plugins.map(({ descriptor: { manifest } }) =>
      [manifest.pluginId, manifest.dependencies.map(dependency => dependency.pluginId)] as const,
    ));
    coreProjections.set(value, dependencies);
    return deepFreeze({ ok: true as const, value });
  }

  static project(core: CoreGraphIR, unitId: string): TrustedResult<UnitCoreIR> {
    const dependencies = coreProjections.get(core);
    if (!dependencies) {
      return failure([diagnostic("CORE_IR_DIGEST_MISMATCH", "CoreGraphIR was not produced by TrustedCoreCompiler.normalize", "/core")]);
    }
    if (core.coreIrVersion !== CORE_IR_VERSION) {
      return failure([diagnostic("CORE_IR_VERSION_UNSUPPORTED", `Unsupported Core IR version '${core.coreIrVersion}'; expected '${CORE_IR_VERSION}'`, "/coreIrVersion")]);
    }
    const unit = core.units.find(candidate => candidate.id === unitId);
    if (!unit) {
      return failure([diagnostic("UNIT_NOT_FOUND", `Unit '${unitId}' is not present in the CoreGraphIR`, "/units", { unitId })]);
    }

    const nodes = core.nodes.filter(node => node.unitId === unitId);
    const projectedNodeIds = new Set(nodes.map(node => node.id));
    const edges = core.edges.filter(edge => projectedNodeIds.has(edge.source.nodeId) && projectedNodeIds.has(edge.target.nodeId));
    const channelBoundaries = projectChannelBoundaries(core, unitId);

    // Relevant locks cover the Unit, local node and port types, and adjacent
    // channel bridges, wire types and endpoint contracts.
    const providers = new Set<string>([unit.pluginId]);
    for (const node of nodes) {
      providers.add(node.typeId.split("/")[0]);
      for (const port of node.ports) providers.add(port.typeId.split("/")[0]);
    }
    for (const { channel, sourceContract, targetContract } of channelBoundaries) {
      providers.add(channel.bridge.pluginId);
      providers.add(channel.wireSchema.typeId.split("/")[0]);
      for (const endpoint of [sourceContract, targetContract]) {
        providers.add(endpoint.targetId.split("/")[0]);
        providers.add(endpoint.typeId.split("/")[0]);
      }
    }
    // Set iteration also visits newly added dependencies, including transitive ones.
    for (const provider of providers) {
      for (const dependency of dependencies.get(provider) ?? []) providers.add(dependency);
    }
    const pluginLocks = core.pluginLocks.filter(lock => providers.has(lock.pluginId));
    const driverBindingRefs = core.driverBindingRefs.filter(ref => ref.unitId === unitId);
    const fields = {
      coreIrVersion: core.coreIrVersion,
      unit,
      nodes,
      edges,
      channelBoundaries,
      pluginLocks,
      driverBindingRefs,
    };

    const value = deepFreeze({
      ...fields,
      coreIrSha256: core.coreIrSha256,
      unitIrSha256: semanticHash(fields),
      sourceUnitCount: core.units.length,
    });
    unitProjections.add(value);
    return deepFreeze({ ok: true as const, value });
  }

  static isTrustedUnitProjection(unit: unknown): unit is UnitCoreIR {
    return typeof unit === "object" && unit !== null && unitProjections.has(unit);
  }
}
