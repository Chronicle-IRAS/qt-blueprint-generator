// Read-only views over the same schema gate and trusted registry as the Qt editor.
import { readBlueprintDocument, type BlueprintDocumentReadResult } from "./blueprint-document-reader.js";
import { catalog } from "./blueprint-project.js";
import { declaredStaticPorts } from "./blueprint-topology.js";
import { QbgError, type Context, type Result, type Source } from "./qbg-core.js";
import type { Diagnostic, PluginLock } from "./semantic-validator.js";

type Read = Extract<BlueprintDocumentReadResult, { status: "read" }>;
type Endpoint = { nodeId: string; portId: string };
type ChannelEnd = Endpoint & { unitId: string };

// The reader has checked the machine schema. Project only the fields we need,
// never unit settings, complete property bags, wire schemas or driver locators.
interface Graph {
  projectId: string;
  projectName: string;
  pluginLocks: readonly PluginLock[];
  units: readonly { id: string; targetId: string; pluginId: string }[];
  edges: readonly { id: string; kind: string; source: Endpoint; target: Endpoint }[];
  channels: readonly {
    id: string; source: ChannelEnd; target: ChannelEnd; wireSchema: { typeId: string };
    bridge: { pluginId: string; version: string; endpointDriverBindingIds?: { source?: string[]; target?: string[] } };
  }[];
  driverBindings: readonly { id: string; unitId: string; mode: string }[];
}

function hint({ code, path }: Diagnostic): string {
  if (code === "JSON_PARSE_ERROR") return "Provide one UTF-8 JSON document.";
  if (code === "STRUCTURE_INVALID" && path.endsWith("/direction")) return "Use 'in' or 'out'.";
  if (code === "STRUCTURE_INVALID" || code === "SCHEMA_VERSION_UNSUPPORTED")
    return "Check this JSON pointer against schemas/blueprint-v2.schema.json.";
  if (code.startsWith("DUPLICATE_")) return "Choose unique IDs and update references to each affected item.";
  if (code.includes("LOCK") || code === "PLUGIN_UNTRUSTED")
    return "Check package versions and pins against an independent --trust bundle.";
  if (code === "EDGE_CROSS_UNIT") return "Use a channel and a compatible bridge between build units.";
  if (code.startsWith("BRIDGE_") || code.startsWith("DRIVER_"))
    return "Check the bridge mapping and each endpoint's local driver bindings.";
  if (code.endsWith("_NOT_FOUND")) return "Reference an existing, unambiguous ID in the correct unit.";
  return "Compare the declaration, ports and supported targets with qbg plugins describe <pluginId>.";
}

function open(ctx: Context, source: Source, offset: number, limit: number) {
  const result = readBlueprintDocument(source.sourceText, ctx.registry);
  const counts: Record<string, number> = {};
  const omitted: Record<string, number> = {};
  const page = { offset, limit, nextOffset: null as number | null, omitted };
  // A single offset advances every list, including diagnostics. Count the
  // complete graph before projecting the requested rows.
  function rows<T>(name: string, items: readonly T[]): T[] {
    counts[name] = items.length;
    const end = offset + limit;
    if (end < items.length) {
      omitted[name] = items.length - end;
      page.nextOffset = end;
    }
    return items.slice(offset, end);
  }

  const diagnostics = rows("diagnostics", result.diagnostics).map(d => ({ ...d, hint: hint(d) }));
  const data = {
    file: source.file, sha256: source.sha256, trust: ctx.trust, counts, page,
    schemaValid: result.status === "read", semanticValid: result.status === "read" ? result.semanticValid : null,
  };
  if (result.status === "rejected")
    throw new QbgError(4, "SCHEMA_INVALID", "The input is not a structural Blueprint v2 document.", diagnostics, data);
  const graph = result.document as typeof result.document & Graph;
  return { data, graph, result, diagnostics, rows };
}

export function validate(ctx: Context, source: Source, offset = 0): Result {
  const { data, result, diagnostics } = open(ctx, source, offset, 32);
  if (!result.semanticValid)
    throw new QbgError(5, "SEMANTIC_INVALID", "The blueprint failed semantic validation.", diagnostics, data);
  return { data, diagnostics };
}

function lockSummary(graph: Graph, result: Read) {
  const declared = new Set(graph.pluginLocks.map(lock => lock.pluginId));
  const missing = new Set<string>();
  const issues = new Map<string, string>();
  for (const { pluginId, code } of result.diagnostics) {
    if (!pluginId) continue;
    if ((code === "PLUGIN_LOCK_MISSING" || code === "DEPENDENCY_LOCK_MISSING") && !declared.has(pluginId))
      missing.add(pluginId);
    if (code === "DUPLICATE_PLUGIN_LOCK") issues.set(pluginId, "duplicate");
    if (issues.has(pluginId)) continue;
    if (code === "PLUGIN_UNTRUSTED") issues.set(pluginId, "untrusted");
    if (code === "PLUGIN_LOCK_MISMATCH") issues.set(pluginId, "mismatch");
  }
  return [
    ...graph.pluginLocks.map(({ pluginId, version }) => ({ pluginId, version, status: issues.get(pluginId) ?? "matched" })),
    ...Array.from(missing, pluginId => ({ pluginId, status: "missing" })),
  ];
}

const graphemes = new Intl.Segmenter(undefined, { granularity: "grapheme" });

function displayName({ properties }: Read["nodes"][number]["data"]) {
  if (!properties || typeof properties !== "object" || !("name" in properties)) return {};
  const name = properties.name;
  if (typeof name !== "string" || !name) return {};
  // Keep whole emoji and combining sequences. A single grapheme can itself
  // contain arbitrarily many code units, so also bound the inspected prefix.
  let count = 0;
  for (const { index, segment } of graphemes.segment(name.slice(0, 257))) {
    if (++count > 64 || index + segment.length > 256)
      return { name: name.slice(0, index), nameTruncated: true };
  }
  return { name };
}

function nodeSummary(node: Read["nodes"][number]) {
  return {
    sourceIndex: node.sourceIndex, id: node.nodeId, unitId: node.unitId, typeId: node.typeId,
    ...displayName(node.data), kind: node.kind, ...(node.kind === "unknown" ? { reasonCodes: node.reasonCodes } : {}),
  };
}

function endpoint({ nodeId, portId }: Endpoint) {
  return { nodeId, portId };
}

export function inspect(ctx: Context, source: Source, offset = 0): Result {
  const { data, graph, result, diagnostics, rows } = open(ctx, source, offset, 24);
  const providers = new Map(catalog(ctx.registry).targets.map(t => [t.targetId, t.pluginId]));
  return { diagnostics, data: {
    ...data, projectId: graph.projectId, projectName: graph.projectName,
    locks: rows("locks", lockSummary(graph, result)),
    units: rows("units", graph.units).map(({ id, targetId, pluginId }) => ({
      id, targetId, pluginId, targetAvailable: providers.get(targetId) === pluginId,
    })),
    nodes: rows("nodes", result.nodes).map(nodeSummary),
    edges: rows("edges", graph.edges).map(({ id, kind, source, target }) => ({
      id, kind, source: endpoint(source), target: endpoint(target),
    })),
    channels: rows("channels", graph.channels).map(({ id, source, target }) => ({
      id, sourceUnitId: source.unitId, targetUnitId: target.unitId,
    })),
    driverBindings: rows("driverBindings", graph.driverBindings).map(d => d.id),
  } };
}

export function topology(ctx: Context, source: Source, offset = 0): Result {
  const { data, graph, result, diagnostics, rows } = open(ctx, source, offset, 16);
  // Resolve against the entire graph, not just this page. Ambiguous node IDs
  // must not silently attach a connection to the first or last declaration.
  const units = new Map<string, string | null>();
  for (const { nodeId, unitId } of result.nodes) units.set(nodeId, units.has(nodeId) ? null : unitId);
  const nodeEnd = (end: Endpoint) => ({ ...endpoint(end), unitId: units.get(end.nodeId) ?? null });
  const channelEnd = (end: ChannelEnd) => ({ ...endpoint(end), unitId: end.unitId });
  const dependencies = graph.channels.filter(c => c.source.unitId !== c.target.unitId);
  return { diagnostics, data: {
    ...data,
    units: rows("units", graph.units).map(({ id, targetId, pluginId }) => ({ id, targetId, pluginId })),
    nodes: rows("nodes", result.nodes).map(node => ({
      ...nodeSummary(node), nodeDefinitionVersion: node.nodeDefinitionVersion, ports: declaredStaticPorts(node.data),
    })),
    edges: rows("edges", graph.edges).map(edge => {
      const source = nodeEnd(edge.source), target = nodeEnd(edge.target);
      const crossUnit = source.unitId === null || target.unitId === null ? null : source.unitId !== target.unitId;
      return { id: edge.id, kind: edge.kind, source, target, crossUnit };
    }),
    channels: rows("channels", graph.channels).map(({ id, source, target, wireSchema, bridge }) => ({
      id, source: channelEnd(source), target: channelEnd(target), wireTypeId: wireSchema.typeId,
      bridge: {
        pluginId: bridge.pluginId, version: bridge.version,
        endpointDriverBindingIds: {
          source: bridge.endpointDriverBindingIds?.source ?? [], target: bridge.endpointDriverBindingIds?.target ?? [],
        },
      },
    })),
    unitDependencies: rows("unitDependencies", dependencies).map(({ id, source, target }) => ({
      channelId: id, sourceUnitId: source.unitId, targetUnitId: target.unitId,
    })),
    driverBindings: rows("driverBindings", graph.driverBindings).map(({ id, unitId, mode }) => ({ id, unitId, mode })),
  } };
}

export function plugins({ registry, trust }: Context, pluginId?: string): Result {
  if (pluginId === undefined) {
    const plugins = registry.snapshot().plugins.map(({ lock, descriptor }) => ({
      pluginId: lock.pluginId, package: lock.package, version: lock.version,
      targets: descriptor.manifest.targets, nodeTypes: descriptor.manifest.nodeTypes,
    }));
    return { data: { trust, plugins } };
  }
  const plugin = registry.getPlugin(pluginId);
  if (!plugin) throw new QbgError(2, "PLUGIN_NOT_FOUND", "No trusted plugin with this ID. Run qbg plugins list.");
  const { manifest, nodeDefinitions, targets, types, bridges } = plugin.descriptor;
  return { data: { trust, ...plugin.lock, dependencies: manifest.dependencies, nodeDefinitions, targets, types, bridges } };
}
