// Test-only trusted descriptors and Blueprint v2 documents for the P2
// TrustedCoreCompiler / QtTargetAdapter contracts. Nothing here is production
// code or a registered plugin; the Registry validates every descriptor first.
import { PluginRegistry } from "./plugin-registry.js";

export const QT_PLUGIN = "org.blueprint.qt";
export const CORE_PLUGIN = "org.blueprint.core";
export const IPC_PLUGIN = "org.blueprint.bridge.ipc";
export const SERIAL_PLUGIN = "org.blueprint.bridge.serial";
export const QT_TARGET = "org.blueprint.qt/widgets";
export const CONTROL = "org.blueprint.core/control-flow@1";
export const WIRE = "org.blueprint.bridge.ipc/message@1";
export const NODE_VERSION = "1.0.0-draft.1";
export const BRIDGE_VERSION = "0.1.0-draft.1";
export const CORE_IR_VERSION = "1.0-draft";

/** The nine Qt declaration types currently accepted by RuntimeAssembler::portTypes(). */
export const QT_TYPES = [
  "bool", "int", "double", "QString", "QByteArray",
  "QStringList", "QVariantList", "QVariantMap", "QVariant",
] as const;
export type QtType = typeof QT_TYPES[number];
export const qtType = (name: QtType | string) => `${QT_PLUGIN}/${name}@1`;

export type Direction = "in" | "out";
export type Kind = "control" | "data" | "event";
export interface Port { id: string; name: string; direction: Direction; kind: Kind; typeId: string }
export interface Unit { id: string; targetId: string; pluginId: string; settings: unknown }
export interface Node { id: string; unitId: string; typeId: string; nodeDefinitionVersion: string; properties: unknown; ports: Port[] }
export interface Endpoint { nodeId: string; portId: string }
export interface Edge { id: string; kind: Kind; source: Endpoint; target: Endpoint }
export interface ChannelEndpoint extends Endpoint { unitId: string }
export interface Channel {
  id: string; source: ChannelEndpoint; target: ChannelEndpoint;
  wireSchema: { typeId: string; schema: unknown };
  bridge: { pluginId: string; version: string; configuration: unknown; endpointDriverBindingIds?: { source?: string[]; target?: string[] } };
}
export interface DriverBinding { id: string; unitId: string; mode: "Snapshot" | "Reference"; interfaceContract: unknown; files: { path: string; sha256: string }[] }
export interface BlueprintDocument {
  schemaVersion: 2; projectId: string; projectName: string;
  pluginLocks: { pluginId: string; package: string; version: string; sha256: string; pluginApiVersion: string }[];
  units: Unit[]; nodes: Node[]; edges: Edge[]; channels: Channel[]; driverBindings: DriverBinding[];
  extensions: Record<string, unknown>;
}

const port = (id: string, name: string, direction: Direction, kind: Kind, typeId: string): Port =>
  ({ id, name, direction, kind, typeId });

const flowIn = (): Port => port("flow-in", "Flow", "in", "control", CONTROL);
const flowOut = (): Port => port("flow-out", "Flow", "out", "control", CONTROL);

export const qtPorts = (options: FixtureOptions = {}) => {
  const extra = options.extraType;
  return {
    start: flowOut(),
    end: flowIn(),
    logic: [
      flowIn(), flowOut(),
      ...QT_TYPES.map(name => port(`${name}-out`, name, "out", "data", qtType(name))),
      ...(extra ? [port(`${extra.portName}-out`, extra.portName, "out", "data", extra.typeId)] : []),
    ],
    page: [
      flowIn(), flowOut(),
      ...QT_TYPES.map(name => port(`${name}-in`, name, "in", "data", qtType(name))),
      ...(extra ? [port(`${extra.portName}-in`, extra.portName, "in", "data", extra.typeId)] : []),
    ],
  };
};

export interface FixtureOptions {
  /** Register one additional non-Qt type and port on both logic and page definitions. */
  extraType?: { portName: string; typeId: string };
  /** Declare an explicit compatibility edge that the Qt target must still not use implicitly. */
  compatibility?: { from: string; to: string };
  /** Use a different, still Registry-valid target identity (adapter must reject it). */
  targetId?: string;
  /** Register an additional Qt-namespaced node type the closed adapter does not support. */
  extraNodeType?: boolean;
  /** Register extra Qt-namespaced node types carrying only one control input/output. */
  extraFlowNodeTypes?: string[];
  /** Define the UiPage without data inputs (for Start -> UiPage -> End positives). */
  emptyPage?: boolean;
}

interface NodeDefinition {
  typeId: string; nodeDefinitionVersion: string; title: string; supportedTargets: string[];
  propertiesSchema: unknown; portMode: "static"; ports: Port[];
}
interface Descriptor {
  descriptorVersion: "1.0-draft";
  manifest: Record<string, unknown> & {
    pluginId: string; package: string; version: string; pluginApiVersion: string;
    dependencies: { pluginId: string; version: string }[];
  };
  nodeDefinitions: NodeDefinition[];
  types: { typeId: string; compatibleTo: string[] }[];
  targets: { targetId: string; supportedNodeDefinitions: { typeId: string; nodeDefinitionVersion: string }[] }[];
  bridges: { version: string; mappings: Record<string, string>[]; requiredDriverCount: { source: number; target: number } }[];
}

export const pin = (pluginId: string, packageName = `${pluginId}.package`, sha = "a") =>
  ({ pluginId, package: packageName, version: "0.1.0", sha256: sha.repeat(64), pluginApiVersion: "1.0-draft" });

const manifest = (pluginId: string, packageName: string, version: string,
  nodeTypes: string[], targetIds: string[], dependencies: { pluginId: string; version: string }[] = []) => ({
  manifestVersion: "1.0-draft", pluginId, package: packageName, version,
  pluginApiVersion: "1.0-draft", supportedBlueprintSchemas: [2],
  nodeTypes, targets: targetIds, capabilities: ["nodes.define", "types.define", "target.lower"],
  dependencies,
});

const definition = (typeId: string, title: string, ports: Port[], targetId = QT_TARGET): NodeDefinition => ({
  typeId, nodeDefinitionVersion: NODE_VERSION, title, supportedTargets: [targetId],
  propertiesSchema: true, portMode: "static", ports,
});

export const qtPins = () => [pin(QT_PLUGIN, "blueprint-qt-target", "a"), pin(CORE_PLUGIN, "blueprint-core", "b")];

export function qtDescriptors(options: FixtureOptions = {}): Descriptor[] {
  const ports = qtPorts(options);
  const targetId = options.targetId ?? QT_TARGET;
  const nodeTypes = ["start", "end", "logic-module", "ui-page"].map(name => `${QT_PLUGIN}/${name}`);
  if (options.extraNodeType) nodeTypes.push(`${QT_PLUGIN}/probe`);
  for (const name of options.extraFlowNodeTypes ?? []) nodeTypes.push(`${QT_PLUGIN}/${name}`);
  const pagePorts = options.emptyPage ? [flowIn(), flowOut()] : ports.page;
  const types = QT_TYPES.map(name => ({ typeId: qtType(name), compatibleTo: [] as string[] }));
  if (options.extraType) types.push({ typeId: options.extraType.typeId, compatibleTo: [] });
  if (options.compatibility) {
    const source = types.find(t => t.typeId === options.compatibility!.from);
    if (!source) throw new Error(`Compatibility source type is not a Qt declaration: ${options.compatibility.from}`);
    source.compatibleTo.push(options.compatibility.to);
  }
  return [
    {
      descriptorVersion: "1.0-draft",
      manifest: {
        ...manifest(QT_PLUGIN, "blueprint-qt-target", "0.1.0", nodeTypes, [targetId],
          [{ pluginId: CORE_PLUGIN, version: "0.1.0" }]),
        capabilities: ["nodes.define", "types.define", "target.lower", "connections.validate"],
      },
      nodeDefinitions: [
        definition(`${QT_PLUGIN}/start`, "Start", [ports.start], targetId),
        definition(`${QT_PLUGIN}/end`, "End", [ports.end], targetId),
        definition(`${QT_PLUGIN}/logic-module`, "Logic Module", ports.logic, targetId),
        definition(`${QT_PLUGIN}/ui-page`, "UI Page", pagePorts, targetId),
        ...(options.extraNodeType ? [definition(`${QT_PLUGIN}/probe`, "Probe", ports.logic, targetId)] : []),
        ...(options.extraFlowNodeTypes ?? []).map(name =>
          definition(`${QT_PLUGIN}/${name}`, name, [flowIn(), flowOut()], targetId)),
      ],
      types,
      targets: [{ targetId, supportedNodeDefinitions: nodeTypes.map(typeId => ({ typeId, nodeDefinitionVersion: NODE_VERSION })) }],
      bridges: [],
    },
    {
      descriptorVersion: "1.0-draft",
      manifest: manifest(CORE_PLUGIN, "blueprint-core", "0.1.0", [], []),
      nodeDefinitions: [],
      types: [{ typeId: CONTROL, compatibleTo: [] }],
      targets: [], bridges: [],
    },
  ];
}

export function bridgeDescriptor(pluginId: string, version: string, wireTypeId: string,
  requiredDriverCount = { source: 0, target: 0 }): Descriptor {
  const packageName = pluginId === IPC_PLUGIN ? "blueprint-bridge-ipc" : "blueprint-bridge-serial";
  return {
    descriptorVersion: "1.0-draft",
    manifest: {
      ...manifest(pluginId, packageName, "0.1.0", [], []),
      dependencies: [{ pluginId: QT_PLUGIN, version: "0.1.0" }],
    },
    nodeDefinitions: [],
    types: [{ typeId: wireTypeId, compatibleTo: [] }],
    targets: [],
    bridges: [{
      version,
      requiredDriverCount,
      mappings: [{
        sourceTargetId: QT_TARGET, targetTargetId: QT_TARGET,
        sourceTypeId: qtType("QString"), targetTypeId: qtType("QString"), wireTypeId,
      }],
    }],
  };
}

export const allPins = () => [
  pin(QT_PLUGIN, "blueprint-qt-target", "a"),
  pin(CORE_PLUGIN, "blueprint-core", "b"),
  pin(IPC_PLUGIN, "blueprint-bridge-ipc", "c"),
  pin(SERIAL_PLUGIN, "blueprint-bridge-serial", "d"),
];

export const bridgePin = (pluginId: string) => ({
  ...pin(pluginId, pluginId === IPC_PLUGIN ? "blueprint-bridge-ipc" : "blueprint-bridge-serial",
    pluginId === IPC_PLUGIN ? "c" : "d"),
});

export function registry(options: FixtureOptions & { bridges?: boolean } = {}): PluginRegistry {
  const value = new PluginRegistry();
  const descriptors: Descriptor[] = qtDescriptors(options);
  if (options.bridges) {
    descriptors.push(bridgeDescriptor(IPC_PLUGIN, BRIDGE_VERSION, WIRE));
    descriptors.push(bridgeDescriptor(SERIAL_PLUGIN, BRIDGE_VERSION, `${SERIAL_PLUGIN}/message@1`, { source: 1, target: 1 }));
  }
  const result = value.register(descriptors, allPins());
  if (result.diagnostics.length) throw new Error(`Fixture registry rejected: ${JSON.stringify(result.diagnostics)}`);
  return value;
}

export const locks = () => qtPins().map(p => ({ ...p }));

export function node(id: string, unitId: string, typeName: string, ports: Port[], properties: unknown = {}): Node {
  return { id, unitId, typeId: `${QT_PLUGIN}/${typeName}`, nodeDefinitionVersion: NODE_VERSION, properties, ports: ports.map(p => ({ ...p })) };
}

/** One Qt unit: Start -> LogicModule -> terminal UiPage -> End with every Qt data type. */
export function qtDocument(options: FixtureOptions = {}): BlueprintDocument {
  const ports = qtPorts(options);
  const targetId = options.targetId ?? QT_TARGET;
  const pagePorts = options.emptyPage ? ports.page.filter(p => p.kind === "control") : ports.page;
  const names = ports.logic
    .filter(p => p.kind === "data" && p.direction === "out")
    .map(p => p.name)
    .filter(name => pagePorts.some(p => p.kind === "data" && p.direction === "in" && p.name === name));
  return {
    schemaVersion: 2, projectId: "p2-qt", projectName: "P2 Qt document",
    pluginLocks: locks(),
    units: [{ id: "main", targetId, pluginId: QT_PLUGIN, settings: {} }],
    nodes: [
      node("start", "main", "start", [ports.start], { name: "Start" }),
      node("logic", "main", "logic-module", ports.logic, { name: "Compute", description: "produce values" }),
      node("page", "main", "ui-page", pagePorts, { name: "Result", description: "display values" }),
      node("end", "main", "end", [ports.end], { name: "End" }),
    ],
    edges: [
      { id: "flow-start", kind: "control", source: { nodeId: "start", portId: "flow-out" }, target: { nodeId: "logic", portId: "flow-in" } },
      { id: "flow-page", kind: "control", source: { nodeId: "logic", portId: "flow-out" }, target: { nodeId: "page", portId: "flow-in" } },
      { id: "flow-end", kind: "control", source: { nodeId: "page", portId: "flow-out" }, target: { nodeId: "end", portId: "flow-in" } },
      ...names.map(name => ({
        id: `data-${name}`, kind: "data" as const,
        source: { nodeId: "logic", portId: `${name}-out` },
        target: { nodeId: "page", portId: `${name}-in` },
      })),
    ],
    channels: [], driverBindings: [],
    extensions: { "org.example.editor": { zoom: 1.5, hidden: ["logic"] } },
  };
}

/** Two Qt units joined only by a channel. No ordinary edge crosses the Unit boundary. */
export function multiUnitDocument(options: { bridge?: "ipc" | "serial" } = {}): BlueprintDocument {
  const ports = qtPorts();
  const serial = options.bridge === "serial";
  const bridgePlugin = serial ? SERIAL_PLUGIN : IPC_PLUGIN;
  const wire = serial ? `${SERIAL_PLUGIN}/message@1` : WIRE;
  return {
    schemaVersion: 2, projectId: "p2-multi", projectName: "P2 multi-unit",
    pluginLocks: [...locks(), bridgePin(bridgePlugin)],
    units: [
      { id: "main", targetId: QT_TARGET, pluginId: QT_PLUGIN, settings: {} },
      { id: "peer", targetId: QT_TARGET, pluginId: QT_PLUGIN, settings: { role: "peer" } },
    ],
    nodes: [
      node("main-logic", "main", "logic-module", ports.logic, { name: "Producer" }),
      node("peer-page", "peer", "ui-page", ports.page, { name: "Consumer" }),
    ],
    edges: [],
    channels: [{
      id: "message-channel",
      source: { unitId: "main", nodeId: "main-logic", portId: "QString-out" },
      target: { unitId: "peer", nodeId: "peer-page", portId: "QString-in" },
      wireSchema: { typeId: wire, schema: { type: "object" } },
      bridge: {
        pluginId: bridgePlugin, version: BRIDGE_VERSION, configuration: { codec: "utf8-json" },
        ...(serial ? { endpointDriverBindingIds: { source: ["main-driver"], target: ["peer-driver"] } } : {}),
      },
    }],
    driverBindings: serial ? [
      { id: "main-driver", unitId: "main", mode: "Snapshot", interfaceContract: { interfaceId: "p2/serial" }, files: [{ path: "drivers/main.cpp", sha256: "1".repeat(64) }] },
      { id: "peer-driver", unitId: "peer", mode: "Reference", interfaceContract: { interfaceId: "p2/serial" }, files: [] },
    ] : [],
    extensions: {},
  };
}

/** Same single-unit graph plus an unrelated Unit that must not perturb local projection. */
export function withUnrelatedUnit(document: BlueprintDocument): BlueprintDocument {
  const peer = structuredClone(document);
  peer.units.push({ id: "peer", targetId: QT_TARGET, pluginId: QT_PLUGIN, settings: {} });
  peer.nodes.push(node("peer-logic", "peer", "logic-module", qtPorts().logic, { name: "Unrelated" }));
  return peer;
}

/** Reverse every ID-keyed collection while preserving each record's payload arrays. */
export function shuffled(document: BlueprintDocument): BlueprintDocument {
  const copy = structuredClone(document);
  copy.pluginLocks.reverse(); copy.units.reverse(); copy.nodes.reverse(); copy.edges.reverse();
  copy.channels.reverse(); copy.driverBindings.reverse();
  return copy;
}

export const text = (document: unknown) => JSON.stringify(document, null, 2);
