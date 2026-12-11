import { createHash } from "node:crypto";
import { describe, expect, it } from "vitest";
import { TrustedCoreCompiler } from "./trusted-core-compiler.js";
import type { CoreGraphIR, UnitCoreIR } from "./trusted-core-compiler.js";
import type { Diagnostic } from "./semantic-validator.js";
import { PluginRegistry } from "./plugin-registry.js";
import {
  BRIDGE_VERSION, CONTROL, CORE_IR_VERSION, CORE_PLUGIN, IPC_PLUGIN, QT_PLUGIN, QT_TARGET, WIRE,
  allPins, bridgeDescriptor, type BlueprintDocument,
  locks, multiUnitDocument, qtDescriptors, qtDocument, qtPorts, qtType, registry,
  shuffled, text, withUnrelatedUnit,
} from "./p2-fixtures.js";

const fail = (diagnostics: readonly Diagnostic[]): never => {
  throw new Error(`Expected success, got: ${JSON.stringify(diagnostics)}`);
};

function core(document: BlueprintDocument, reg = registry()): CoreGraphIR {
  const result = TrustedCoreCompiler.normalize(text(document), reg);
  if (!result.ok) return fail(result.diagnostics);
  return result.value;
}

function project(value: CoreGraphIR, unitId = "main"): UnitCoreIR {
  const result = TrustedCoreCompiler.project(value, unitId);
  if (!result.ok) return fail(result.diagnostics);
  return result.value;
}

const codes = (result: { diagnostics: readonly Diagnostic[] }) => result.diagnostics.map(d => d.code);
const sha256 = (value: string) => createHash("sha256").update(value, "utf8").digest("hex");

function canonical(value: unknown): string {
  if (Array.isArray(value)) return `[${value.map(canonical).join(",")}]`;
  if (value !== null && typeof value === "object") {
    const record = value as Record<string, unknown>;
    return `{${Object.keys(record).sort().map(key => `${JSON.stringify(key)}:${canonical(record[key])}`).join(",")}}`;
  }
  return JSON.stringify(value);
}

const sha = (value: string) => /^[0-9a-f]{64}$/.test(value);

describe("TrustedCoreCompiler.normalize", () => {
  it("rejects an overflowing JSON number instead of giving it the digest of null", () => {
    const document = qtDocument();
    document.nodes[1].properties = { magnitude: "REPLACE_NUMBER" };
    const source = text(document).replace('"REPLACE_NUMBER"', "1e400");
    const result = TrustedCoreCompiler.normalize(source, registry());
    expect(result.ok).toBe(false);
    if (!result.ok) expect(codes(result)).toContain("CORE_NUMBER_OUT_OF_RANGE");
  });

  it("hashes deeply nested opaque fields without recursive serialization", () => {
    const document = qtDocument();
    Object.assign(document.nodes[1], { metadata: "REPLACE_METADATA" });
    const nested = "[".repeat(10000) + "null" + "]".repeat(10000);
    const source = text(document).replace('"REPLACE_METADATA"', nested);
    const result = TrustedCoreCompiler.normalize(source, registry());
    if (!result.ok) return fail(result.diagnostics);
    expect(project(result.value).unitIrSha256).toMatch(/^[0-9a-f]{64}$/);
  });

  it("normalizes the single-Qt chain with the Draft Core envelope", () => {
    const value = core(qtDocument());
    expect(value.coreIrVersion).toBe(CORE_IR_VERSION);
    expect(value.projectId).toBe("p2-qt");
    expect(value.units.map(u => u.id)).toEqual(["main"]);
    expect(value.nodes.map(n => n.id).sort()).toEqual(["end", "logic", "page", "start"]);
    expect(value.edges).toHaveLength(12);
    expect(value.channels).toEqual([]);
    expect(value.driverBindingRefs).toEqual([]);
    expect(value.pluginLocks.map(l => l.pluginId).sort()).toEqual([CORE_PLUGIN, QT_PLUGIN]);
    expect(sha(value.coreIrSha256)).toBe(true);
  });

  it("keeps unknown semantic fields on units, nodes and edges", () => {
    const document = qtDocument();
    document.nodes[1].properties = { name: "Compute", "org.example.semantic": { precision: 3 } };
    (document.nodes[1] as unknown as Record<string, unknown>)["org.example.custom"] = { emit: "value" };
    (document.edges[0] as unknown as Record<string, unknown>)["org.example.edge"] = { priority: 1 };
    const value = core(document);
    expect(value.nodes.find(n => n.id === "logic")).toMatchObject({ properties: { "org.example.semantic": { precision: 3 } } });
    expect((value.nodes.find(n => n.id === "logic") as unknown as Record<string, unknown>)["org.example.custom"]).toEqual({ emit: "value" });
    expect((value.edges.find(e => e.id === "flow-start") as unknown as Record<string, unknown>)["org.example.edge"]).toEqual({ priority: 1 });
  });

  it("ignores projectName, extensions and top-level presentation data in the digest", () => {
    const first = core(qtDocument());
    const document = qtDocument();
    document.projectName = "A completely different title";
    document.extensions = { "org.example.editor": { zoom: 7, selected: ["page"], dirty: true } };
    Object.assign(document, {
      layout: { page: { x: 10, y: 20 } },
      zoom: 7,
      selection: ["page"],
      selected: "page",
    });
    const second = core(document);
    expect(second.coreIrSha256).toBe(first.coreIrSha256);
    expect(project(second).unitIrSha256).toBe(project(first).unitIrSha256);
  });

  it("rejects unrecognized document fields before producing a Core digest", () => {
    const document = { ...qtDocument(), executionPolicy: { retries: 3 }, "custom~/mode": "strict" };
    const result = TrustedCoreCompiler.normalize(text(document), registry());
    expect(result.ok).toBe(false);
    if (!result.ok) {
      expect(result.diagnostics.map(({ code, path }) => ({ code, path }))).toEqual([
        { code: "CORE_DOCUMENT_FIELD_UNSUPPORTED", path: "/custom~0~1mode" },
        { code: "CORE_DOCUMENT_FIELD_UNSUPPORTED", path: "/executionPolicy" },
      ]);
    }
  });

  it("produces the same digest regardless of ID-keyed collection order", () => {
    const first = core(qtDocument());
    const second = core(shuffled(qtDocument()));
    expect(second.coreIrSha256).toBe(first.coreIrSha256);
    expect(project(second).unitIrSha256).toBe(project(first).unitIrSha256);
  });

  it("changes the digest for meaningful semantic edits", () => {
    const baseline = core(qtDocument()).coreIrSha256;
    const properties = qtDocument();
    (properties.nodes[1].properties as Record<string, unknown>).description = "different";
    expect(core(properties).coreIrSha256).not.toBe(baseline);

    const descriptors = qtDescriptors();
    for (const definition of descriptors[0].nodeDefinitions) {
      for (const port of definition.ports) {
        if (port.id === "QString-out" || port.id === "QString-in") port.typeId = qtType("QByteArray");
      }
    }
    const reg = new PluginRegistry();
    expect(reg.register(descriptors, allPins()).diagnostics).toEqual([]);
    const portType = qtDocument();
    for (const id of ["logic", "page"]) {
      const port = portType.nodes.find(n => n.id === id)!.ports.find(p => p.id === "QString-out" || p.id === "QString-in")!;
      port.typeId = qtType("QByteArray");
    }
    expect(core(portType, reg).coreIrSha256).not.toBe(baseline);

    const endpoint = qtDocument();
    endpoint.edges = endpoint.edges.filter(e => e.id !== "flow-end");
    endpoint.edges.find(e => e.id === "flow-page")!.target = { nodeId: "end", portId: "flow-in" };
    expect(core(endpoint).coreIrSha256).not.toBe(baseline);
  });

  it("rejects malformed JSON, unsupported schema versions and untrusted graphs with diagnostics", () => {
    const malformed = TrustedCoreCompiler.normalize("{ not json", registry());
    expect(malformed.ok).toBe(false);
    if (!malformed.ok) {
      expect(malformed.diagnostics.length).toBeGreaterThan(0);
      expect(malformed.diagnostics.every(d => d.severity === "error")).toBe(true);
    }

    const version = qtDocument() as unknown as Record<string, unknown>;
    version.schemaVersion = 3;
    const unsupported = TrustedCoreCompiler.normalize(text(version), registry());
    expect(unsupported.ok).toBe(false);

    const unknown = qtDocument();
    unknown.nodes[1].typeId = "org.blueprint.qt/absent";
    const unknownResult = TrustedCoreCompiler.normalize(text(unknown), registry());
    expect(unknownResult.ok).toBe(false);
    if (!unknownResult.ok) expect(codes(unknownResult)).toContain("NODE_DEFINITION_UNKNOWN");

    const untrusted = qtDocument();
    untrusted.pluginLocks = untrusted.pluginLocks.filter(l => l.pluginId !== QT_PLUGIN);
    const untrustedResult = TrustedCoreCompiler.normalize(text(untrusted), registry());
    expect(untrustedResult.ok).toBe(false);
    if (!untrustedResult.ok) expect(codes(untrustedResult)).toContain("PLUGIN_LOCK_MISSING");
  });

  it("returns repeatable diagnostics without mutating the caller's document text", () => {
    const document = qtDocument();
    document.nodes[2].ports = document.nodes[2].ports.filter(p => p.id !== "int-in");
    const source = text(document);
    const first = TrustedCoreCompiler.normalize(source, registry());
    const second = TrustedCoreCompiler.normalize(source, registry());
    expect(first.ok).toBe(false);
    expect(JSON.stringify(first)).toBe(JSON.stringify(second));
    expect(source).toBe(text(document));
  });
});

describe("TrustedCoreCompiler.project", () => {
  it("allows both published hashes to be verified from their semantic fields", () => {
    const graph = core(qtDocument());
    const { coreIrSha256, ...graphFields } = graph;
    expect(coreIrSha256).toBe(sha256(canonical(graphFields)));

    const { unitIrSha256, coreIrSha256: source, sourceUnitCount, ...unitFields } = project(graph);
    expect(source).toBe(coreIrSha256);
    expect(sourceUnitCount).toBe(1);
    expect(unitIrSha256).toBe(sha256(canonical(unitFields)));
  });

  it("derives a frozen, provenance-checked projection with a local semantic digest", () => {
    const value = project(core(qtDocument()));
    expect(value.coreIrVersion).toBe(CORE_IR_VERSION);
    expect(value.unit.id).toBe("main");
    expect(value.unit.targetId).toBe(QT_TARGET);
    expect(value.sourceUnitCount).toBe(1);
    expect(value.nodes.map(n => n.id).sort()).toEqual(["end", "logic", "page", "start"]);
    expect(value.edges).toHaveLength(12);
    expect(value.channelBoundaries).toEqual([]);
    expect(value.pluginLocks.map(l => l.pluginId).sort()).toEqual([CORE_PLUGIN, QT_PLUGIN]);
    expect(sha(value.unitIrSha256)).toBe(true);
    expect(TrustedCoreCompiler.isTrustedUnitProjection(value)).toBe(true);
    expect(Object.isFrozen(value)).toBe(true);
  });

  it("isolates Unit implementations while recording document provenance", () => {
    const document = qtDocument();
    const single = project(core(document));
    const unrelated = project(core(withUnrelatedUnit(document)));
    expect(unrelated.sourceUnitCount).toBe(2);
    expect(unrelated.unitIrSha256).toBe(single.unitIrSha256);
    expect(unrelated.nodes).toEqual(single.nodes);
    expect(unrelated.edges).toEqual(single.edges);
    const largerCore = core(withUnrelatedUnit(document));
    expect(largerCore.coreIrSha256).not.toBe(core(document).coreIrSha256);
  });

  it("excludes unused plugin locks from the local projection and digest", () => {
    const baseline = project(core(qtDocument()));
    const document = qtDocument();
    document.pluginLocks.push({ pluginId: IPC_PLUGIN, package: "blueprint-bridge-ipc", version: "0.1.0", sha256: "c".repeat(64), pluginApiVersion: "1.0-draft" });
    const reg = registry({ bridges: true });
    const withLock = project(core(document, reg), "main");
    expect(withLock.pluginLocks.map(l => l.pluginId).sort()).toEqual([CORE_PLUGIN, QT_PLUGIN]);
    expect(withLock.unitIrSha256).toBe(baseline.unitIrSha256);
    expect(core(document, reg).coreIrSha256).not.toBe(core(qtDocument()).coreIrSha256);
  });

  it("projects multi-unit nodes, adjacent channels and per-Unit drivers without sibling implementations", () => {
    const reg = registry({ bridges: true });
    const value = multiUnitDocument({ bridge: "serial" });
    const source = project(core(value, reg), "main");
    const target = project(core(value, reg), "peer");
    expect(source.sourceUnitCount).toBe(2);
    expect(target.sourceUnitCount).toBe(2);
    expect(source.nodes.map(n => n.id)).toEqual(["main-logic"]);
    expect(target.nodes.map(n => n.id)).toEqual(["peer-page"]);
    expect(source.channelBoundaries.map(c => c.id)).toEqual(["message-channel"]);
    expect(target.channelBoundaries.map(c => c.id)).toEqual(["message-channel"]);
    expect(source.driverBindingRefs.map(d => d.id)).toEqual(["main-driver"]);
    expect(target.driverBindingRefs.map(d => d.id)).toEqual(["peer-driver"]);
    expect(source.nodes.some(n => n.id === "peer-page")).toBe(false);
    expect(source.unitIrSha256).not.toBe(target.unitIrSha256);

    const driver = value.driverBindings.find(d => d.id === "main-driver")!;
    expect(source.driverBindingRefs[0].sha256).toBe(sha256(canonical(driver)));
    expect(sha(source.driverBindingRefs[0].sha256)).toBe(true);
  });

  it("binds the remote channel endpoint contract while excluding remote node implementation", () => {
    const descriptors = qtDescriptors();
    const qt = descriptors[0];
    const alternatePage = structuredClone(qt.nodeDefinitions.find(n => n.typeId === `${QT_PLUGIN}/ui-page`)!);
    alternatePage.typeId = `${QT_PLUGIN}/alternate-page`;
    alternatePage.ports.find(p => p.id === "QString-in")!.typeId = qtType("QByteArray");
    (qt.manifest.nodeTypes as string[]).push(alternatePage.typeId);
    qt.nodeDefinitions.push(alternatePage);
    qt.targets[0].supportedNodeDefinitions.push({
      typeId: alternatePage.typeId, nodeDefinitionVersion: alternatePage.nodeDefinitionVersion,
    });
    const bridge = bridgeDescriptor(IPC_PLUGIN, BRIDGE_VERSION, WIRE);
    bridge.bridges[0].mappings.push({ ...bridge.bridges[0].mappings[0], targetTypeId: qtType("QByteArray") });
    const reg = new PluginRegistry();
    expect(reg.register([...descriptors, bridge], allPins()).diagnostics).toEqual([]);

    const document = multiUnitDocument();
    const baseline = project(core(document, reg));
    expect(baseline.channelBoundaries[0].targetContract).toEqual({
      targetId: QT_TARGET, kind: "data", typeId: qtType("QString"),
    });
    const peer = document.nodes.find(n => n.id === "peer-page")!;
    peer.properties = { name: "Consumer", description: "Remote implementation changed" };
    const edited = project(core(document, reg));
    expect(edited.coreIrSha256).not.toBe(baseline.coreIrSha256);
    expect(edited.unitIrSha256).toBe(baseline.unitIrSha256);

    peer.typeId = alternatePage.typeId;
    peer.ports.find(p => p.id === "QString-in")!.typeId = qtType("QByteArray");
    const changed = project(core(document, reg));
    expect(changed.channelBoundaries[0].channel).toEqual(baseline.channelBoundaries[0].channel);
    expect(changed.channelBoundaries[0].targetContract).toEqual({
      targetId: QT_TARGET, kind: "data", typeId: qtType("QByteArray"),
    });
    expect(changed.unitIrSha256).not.toBe(edited.unitIrSha256);
    expect(changed.nodes).toEqual(baseline.nodes);
  });

  it("records upstream provenance while hashing only local semantic content", () => {
    const value = core(qtDocument());
    const projected = project(value);
    expect(projected.coreIrSha256).toBe(value.coreIrSha256);

    const changed = qtDocument();
    changed.nodes.find(n => n.id === "logic")!.properties = { name: "Compute", description: "changed" };
    const changedCore = core(changed);
    expect(changedCore.coreIrSha256).not.toBe(value.coreIrSha256);
    expect(project(changedCore).unitIrSha256).not.toBe(projected.unitIrSha256);
    expect(project(changedCore).coreIrSha256).toBe(changedCore.coreIrSha256);
  });

  it("rejects absent Units and Core values that were not produced by normalize", () => {
    const value = core(qtDocument());
    const missing = TrustedCoreCompiler.project(value, "absent");
    expect(missing.ok).toBe(false);
    if (!missing.ok) expect(codes(missing)).toContain("UNIT_NOT_FOUND");

    for (const forged of [structuredClone(value), { ...value }, JSON.parse(JSON.stringify(value)) as CoreGraphIR]) {
      const result = TrustedCoreCompiler.project(forged, "main");
      expect(result.ok).toBe(false);
      if (!result.ok) expect(codes(result)).toContain("CORE_IR_DIGEST_MISMATCH");
    }

    const unit = project(value);
    expect(TrustedCoreCompiler.isTrustedUnitProjection(unit)).toBe(true);
    expect(TrustedCoreCompiler.isTrustedUnitProjection(structuredClone(unit))).toBe(false);
    expect(TrustedCoreCompiler.isTrustedUnitProjection(JSON.parse(JSON.stringify(unit)) as unknown)).toBe(false);
    expect(TrustedCoreCompiler.isTrustedUnitProjection({ ...unit, unitIrSha256: "0".repeat(64) })).toBe(false);
    expect(TrustedCoreCompiler.isTrustedUnitProjection(null)).toBe(false);
    expect(TrustedCoreCompiler.isTrustedUnitProjection({})).toBe(false);
  });
});

describe("TrustedCoreCompiler fixture coverage", () => {
  it("runs the real Registry and the complete normalize/project chain for every declared Qt type", () => {
    const reg = registry();
    const value = core(qtDocument(), reg);
    const unit = project(value);
    const dataTypes = new Set(unit.nodes.flatMap(n => n.ports.filter(p => p.kind === "data").map(p => p.typeId)));
    for (const name of ["bool", "int", "double", "QString", "QByteArray", "QStringList", "QVariantList", "QVariantMap", "QVariant"]) {
      expect(dataTypes.has(qtType(name))).toBe(true);
    }
    expect(dataTypes.has(CONTROL)).toBe(false);
    expect(reg.getTarget(QT_TARGET)).toBeDefined();
    expect(reg.getNode(`${QT_PLUGIN}/logic-module`, "1.0.0-draft.1")).toBeDefined();
    expect(reg.snapshot().context.portTypes).toContain(CONTROL);
  });

  it("exposes all descriptor and Blueprint identities with exact declared versions", () => {
    const descriptors = qtDescriptors();
    expect(descriptors[0].nodeDefinitions.map(n => n.typeId)).toEqual([
      "org.blueprint.qt/start", "org.blueprint.qt/end",
      "org.blueprint.qt/logic-module", "org.blueprint.qt/ui-page",
    ]);
    expect(qtPorts().logic.filter(p => p.kind === "data").map(p => p.typeId)).toHaveLength(9);
    expect(locks().map(l => l.pluginId)).toEqual([QT_PLUGIN, CORE_PLUGIN]);
  });
});
