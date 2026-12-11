import { createHash } from "node:crypto";
import { describe, expect, it } from "vitest";
import { TrustedCoreCompiler } from "./trusted-core-compiler.js";
import { QtTargetAdapter } from "./qt-target-adapter.js";
import type { QtLoweringResult, QtTargetIR } from "./qt-target-adapter.js";
import type { UnitCoreIR } from "./trusted-core-compiler.js";
import type { Diagnostic } from "./semantic-validator.js";
import { QT_ADAPTER_DIAGNOSTIC_CODES as C } from "./qt-target-contract.js";
import {
  BRIDGE_VERSION, IPC_PLUGIN, QT_PLUGIN, QT_TARGET, WIRE,
  type BlueprintDocument, type Edge, type Node,
  locks, multiUnitDocument, node, qtDocument, qtPorts, qtType, registry, shuffled, text,
} from "./p2-fixtures.js";

const fail = (diagnostics: readonly Diagnostic[]): never => {
  throw new Error(`Expected success, got: ${JSON.stringify(diagnostics)}`);
};

function unit(document: BlueprintDocument, reg = registry()): UnitCoreIR {
  const core = TrustedCoreCompiler.normalize(text(document), reg);
  if (!core.ok) return fail(core.diagnostics);
  const projected = TrustedCoreCompiler.project(core.value, "main");
  if (!projected.ok) return fail(projected.diagnostics);
  return projected.value;
}

type LowerResult = QtLoweringResult<QtTargetIR>;

// Independent expectation from RuntimeAssembler::portTypes(), not the adapter table.
const QT_META_TYPES: Readonly<Record<string, string>> = {
  bool: "QMetaType::Bool", int: "QMetaType::Int", double: "QMetaType::Double",
  QString: "QMetaType::QString", QByteArray: "QMetaType::QByteArray",
  QStringList: "QMetaType::QStringList", QVariantList: "QMetaType::QVariantList",
  QVariantMap: "QMetaType::QVariantMap", QVariant: "QMetaType::UnknownType",
};

const codes = (result: { diagnostics: readonly Diagnostic[] }) => result.diagnostics.map(d => d.code);
const expectCode = (result: LowerResult, code: string) => {
  expect(result.ok).toBe(false);
  if (!result.ok) expect(codes(result)).toContain(code);
};

const logicClone = (document: BlueprintDocument, id: string) => {
  const source = document.nodes.find(n => n.id === "logic")!;
  document.nodes.push({ ...structuredClone(source), id });
};

const edge = (id: string, source: string, sourcePort: string, target: string, targetPort: string, kind: Edge["kind"] = "control"): Edge =>
  ({ id, kind, source: { nodeId: source, portId: sourcePort }, target: { nodeId: target, portId: targetPort } });

function documentOf(nodes: Node[], edges: Edge[]): BlueprintDocument {
  return {
    schemaVersion: 2, projectId: "p2-topology", projectName: "P2 topology",
    pluginLocks: locks(),
    units: [{ id: "main", targetId: QT_TARGET, pluginId: QT_PLUGIN, settings: {} }],
    nodes, edges, channels: [], driverBindings: [], extensions: {},
  };
}

const controls = () => {
  const ports = qtPorts();
  return { start: ports.start, end: ports.end };
};

const startNode = () => node("start", "main", "start", [controls().start], { name: "Start" });
const endNode = () => node("end", "main", "end", [controls().end], { name: "End" });
const logicNode = (id: string) => node(id, "main", "logic-module", qtPorts().logic, { name: id, description: `${id} description` });

describe("QtTargetAdapter.lower", () => {
  it("produces the same serialized plan after reordering the source graph", () => {
    const document = qtDocument();
    const first = QtTargetAdapter.lower(unit(document));
    const second = QtTargetAdapter.lower(unit(shuffled(document)));
    expect(first.ok).toBe(true);
    expect(JSON.stringify(second)).toBe(JSON.stringify(first));
  });

  it("rejects an edge carrying semantics the runtime cannot represent", () => {
    const document = qtDocument();
    Object.assign(document.edges[0], { condition: "on-success" });
    expectCode(QtTargetAdapter.lower(unit(document)), C.UNSUPPORTED_EXTRA_FIELD);
  });

  it("lowers the complete linear Qt chain and binds every declared type", () => {
    const projected = unit(qtDocument());
    const result = QtTargetAdapter.lower(projected);
    if (!result.ok) return fail(result.diagnostics);
    expect(result.value.targetId).toBe(QT_TARGET);
    expect(result.value.targetIrVersion).toBe("1.0-draft");
    expect(result.value.unitId).toBe("main");
    expect(result.value.sourceUnitIrSha256).toBe(projected.unitIrSha256);
    expect(JSON.stringify(result.value.body).toLowerCase()).not.toContain("layout");

    const body = result.value.body;
    expect(body.runtimeModel).toBe("linear-widgets-v1");
    expect(body.entryNodeId).toBe("start");
    expect(body.exitNodeId).toBe("end");
    expect(body.terminalPageNodeId).toBe("page");
    expect(body.hasUiPage).toBe(true);
    expect(body.controlChain).toEqual(["start", "logic", "page", "end"]);
    expect(body.controlEdges.map(e => e.edgeId)).toEqual(["flow-start", "flow-page", "flow-end"]);
    expect(body.executionSteps.map(s => [s.order, s.nodeId, s.kind, s.sourceTypeId, s.baseClass])).toEqual([
      [0, "logic", "LogicModule", "org.blueprint.qt/logic-module", "QObject"],
      [1, "page", "UiPage", "org.blueprint.qt/ui-page", "QWidget"],
    ]);
    for (const nodeId of ["logic", "page"]) {
      const step = body.executionSteps.find(s => s.nodeId === nodeId)!;
      const hash = createHash("sha256").update(nodeId, "utf8").digest("hex").slice(0, 16);
      expect(step.className).toBe(`Module_${hash}`);
      expect(step.factoryName).toBe(`createModule_${hash}`);
      expect(step.contractHeaderPath).toBe(`src/modules/${nodeId}/contract.h`);
    }

    const logic = body.executionSteps[0];
    expect(logic.inputs).toEqual([]);
    expect(logic.outputs).toHaveLength(9);
    expect(new Set(logic.outputs.map(output => output.qtType))).toEqual(new Set(Object.keys(QT_META_TYPES)));
    for (const output of logic.outputs) {
      expect(output.name).toBe(output.qtType);
      expect(output.qtMetaType).toBe(QT_META_TYPES[output.qtType]);
      expect(output.sourceTypeId).toBe(`org.blueprint.qt/${output.qtType}@1`);
    }

    const page = body.executionSteps[1];
    expect(page.outputs).toEqual([]);
    expect(page.inputs).toHaveLength(9);
    expect(page.inputBindings).toHaveLength(9);
    for (const binding of page.inputBindings) {
      expect(binding.sourceNodeId).toBe("logic");
      expect(binding.name).toBe(binding.qtType);
      expect(binding.qtMetaType).toBe(QT_META_TYPES[binding.qtType]);
      expect(binding.sourceTypeId).toBe(`org.blueprint.qt/${binding.qtType}@1`);
    }

    const repeated = QtTargetAdapter.lower(projected);
    expect(repeated.ok).toBe(true);
    if (repeated.ok) expect(repeated.value).toEqual(result.value);
  });

  it("lowers a Start to End chain without any module", () => {
    const document = documentOf([startNode(), endNode()], [edge("flow", "start", "flow-out", "end", "flow-in")]);
    const result = QtTargetAdapter.lower(unit(document));
    if (!result.ok) return fail(result.diagnostics);
    expect(result.value.body.controlChain).toEqual(["start", "end"]);
    expect(result.value.body.executionSteps).toEqual([]);
    expect(result.value.body.hasUiPage).toBe(false);
    expect(result.value.body.terminalPageNodeId).toBeNull();
  });

  it("lowers Start -> UiPage -> End when the page has no data inputs", () => {
    const document = qtDocument({ emptyPage: true });
    document.nodes = document.nodes.filter(n => n.id !== "logic");
    document.edges = [
      edge("flow-start", "start", "flow-out", "page", "flow-in"),
      edge("flow-end", "page", "flow-out", "end", "flow-in"),
    ];
    const result = QtTargetAdapter.lower(unit(document, registry({ emptyPage: true })));
    if (!result.ok) return fail(result.diagnostics);
    expect(result.value.body.controlChain).toEqual(["start", "page", "end"]);
    expect(result.value.body.executionSteps.map(s => [s.nodeId, s.kind, s.inputs, s.outputs])).toEqual([
      ["page", "UiPage", [], []],
    ]);
    expect(result.value.body.terminalPageNodeId).toBe("page");
  });

  it("lowers a mixed chain of multiple LogicModule steps", () => {
    const nodes = [startNode(), logicNode("first"), logicNode("second"), logicNode("third"), endNode()];
    const document = documentOf(nodes, [
      edge("f1", "start", "flow-out", "first", "flow-in"),
      edge("f2", "first", "flow-out", "second", "flow-in"),
      edge("f3", "second", "flow-out", "third", "flow-in"),
      edge("f4", "third", "flow-out", "end", "flow-in"),
    ]);
    const result = QtTargetAdapter.lower(unit(document));
    if (!result.ok) return fail(result.diagnostics);
    expect(result.value.body.controlChain).toEqual(["start", "first", "second", "third", "end"]);
    expect(result.value.body.executionSteps.map(s => [s.order, s.nodeId, s.kind])).toEqual([
      [0, "first", "LogicModule"], [1, "second", "LogicModule"], [2, "third", "LogicModule"],
    ]);
  });

  it.each(["decision", "external-code"])("rejects a registered but unsupported %s node type", name => {
    const reg = registry({ extraFlowNodeTypes: [name] });
    const document = documentOf(
      [startNode(), node("middle", "main", name, [qtPorts().logic[0], qtPorts().logic[1]], { name: "Middle" }), endNode()],
      [edge("f1", "start", "flow-out", "middle", "flow-in"), edge("f2", "middle", "flow-out", "end", "flow-in")],
    );
    expectCode(QtTargetAdapter.lower(unit(document, reg)), C.NODE_TYPE_UNSUPPORTED);
  });

  it("rejects a merge even when the rest of the graph stays acyclic", () => {
    const document = documentOf(
      [startNode(), logicNode("first"), logicNode("second"), endNode()],
      [
        edge("f1", "start", "flow-out", "first", "flow-in"),
        edge("f2", "first", "flow-out", "end", "flow-in"),
        edge("f3", "second", "flow-out", "end", "flow-in"),
      ],
    );
    expectCode(QtTargetAdapter.lower(unit(document)), C.CONTROL_FLOW_NOT_LINEAR);
  });

  it("returns stable, sorted diagnostics for repeated rejected projections", () => {
    const reg = registry({ bridges: true });
    const multi = unit(multiUnitDocument(), reg);
    const first = QtTargetAdapter.lower(multi);
    const second = QtTargetAdapter.lower(multi);
    expect(first).toEqual(second);
    expect(first.ok).toBe(false);
    if (!first.ok) {
      const paths = first.diagnostics.map(d => `${d.code}:${d.path}`);
      expect(paths).toEqual([...paths].sort());
      expect(paths).toContain(`${C.MULTI_UNIT_UNSUPPORTED}:/unit`);
    }
  });

  it("refuses hand-built or cloned projections even when every hash field is copied", () => {
    const projected = unit(qtDocument());
    expectCode(QtTargetAdapter.lower(structuredClone(projected)), C.UNTRUSTED_PROJECTION);
    expectCode(QtTargetAdapter.lower(JSON.parse(JSON.stringify(projected)) as UnitCoreIR), C.UNTRUSTED_PROJECTION);
    expectCode(QtTargetAdapter.lower({ ...projected, unitIrSha256: "0".repeat(64) }), C.UNTRUSTED_PROJECTION);
    expect(TrustedCoreCompiler.isTrustedUnitProjection(projected)).toBe(true);
  });

  it("rejects multi-Unit documents, channels and driver bindings", () => {
    const reg = registry({ bridges: true });
    expectCode(QtTargetAdapter.lower(unit(multiUnitDocument(), reg)), C.MULTI_UNIT_UNSUPPORTED);

    const channelled = qtDocument();
    channelled.pluginLocks.push({ pluginId: IPC_PLUGIN, package: "blueprint-bridge-ipc", version: "0.1.0", sha256: "c".repeat(64), pluginApiVersion: "1.0-draft" });
    channelled.channels.push({
      id: "self", source: { unitId: "main", nodeId: "logic", portId: "QString-out" },
      target: { unitId: "main", nodeId: "page", portId: "QString-in" },
      wireSchema: { typeId: WIRE, schema: {} },
      bridge: { pluginId: IPC_PLUGIN, version: BRIDGE_VERSION, configuration: {} },
    });
    expectCode(QtTargetAdapter.lower(unit(channelled, reg)), C.CHANNELS_UNSUPPORTED);

    const driven = qtDocument();
    driven.driverBindings.push({ id: "host", unitId: "main", mode: "Snapshot", interfaceContract: {}, files: [] });
    expectCode(QtTargetAdapter.lower(unit(driven)), C.DRIVER_BINDINGS_UNSUPPORTED);
  });

  it("rejects a different target and Unit settings it cannot express", () => {
    const target = "org.blueprint.qt/other-widgets";
    expectCode(QtTargetAdapter.lower(unit(qtDocument({ targetId: target }), registry({ targetId: target }))), C.TARGET_UNSUPPORTED);

    const settings = qtDocument();
    settings.units[0].settings = { language: "en" };
    expectCode(QtTargetAdapter.lower(unit(settings)), C.UNIT_SETTINGS_UNSUPPORTED);
  });

  it("rejects unsupported node types, invalid module IDs and non-linear control flow", () => {
    const probe = qtDocument();
    probe.nodes.find(n => n.id === "logic")!.typeId = `${QT_PLUGIN}/probe`;
    expectCode(QtTargetAdapter.lower(unit(probe, registry({ extraNodeType: true }))), C.NODE_TYPE_UNSUPPORTED);

    const invalidId = qtDocument();
    const logic = invalidId.nodes.find(n => n.id === "logic")!;
    logic.id = "../logic";
    for (const e of invalidId.edges) {
      if (e.source.nodeId === "logic") e.source.nodeId = "../logic";
      if (e.target.nodeId === "logic") e.target.nodeId = "../logic";
    }
    expectCode(QtTargetAdapter.lower(unit(invalidId)), C.MODULE_ID_INVALID);

    const branch = qtDocument();
    logicClone(branch, "logic2");
    branch.edges.push(edge("branch", "start", "flow-out", "logic2", "flow-in"));
    expectCode(QtTargetAdapter.lower(unit(branch)), C.CONTROL_FLOW_NOT_LINEAR);

    const cycle = qtDocument();
    cycle.edges.push(edge("cycle", "logic", "flow-out", "logic", "flow-in"));
    expectCode(QtTargetAdapter.lower(unit(cycle)), C.CONTROL_FLOW_CYCLE);

    const disconnected = qtDocument();
    logicClone(disconnected, "logic2");
    expectCode(QtTargetAdapter.lower(unit(disconnected)), C.CONTROL_FLOW_DISCONNECTED);
  });

  it("enforces the unique Start, End and terminal UiPage cardinalities", () => {
    const starts = qtDocument();
    starts.nodes.push({ ...structuredClone(starts.nodes.find(n => n.id === "start")!), id: "start2" });
    expectCode(QtTargetAdapter.lower(unit(starts)), C.START_NODE_COUNT);

    const ends = qtDocument();
    ends.nodes.push({ ...structuredClone(ends.nodes.find(n => n.id === "end")!), id: "end2" });
    expectCode(QtTargetAdapter.lower(unit(ends)), C.END_NODE_COUNT);

    const pages = qtDocument();
    pages.nodes.push({ ...structuredClone(pages.nodes.find(n => n.id === "page")!), id: "page2" });
    expectCode(QtTargetAdapter.lower(unit(pages)), C.UI_PAGE_COUNT);
  });

  it("rejects UiPage that is not immediately before End", () => {
    const document = qtDocument();
    logicClone(document, "logic2");
    document.edges = document.edges.filter(e => e.id !== "flow-end");
    document.edges.push(edge("page-late", "page", "flow-out", "logic2", "flow-in"));
    document.edges.push(edge("late-end", "logic2", "flow-out", "end", "flow-in"));
    expectCode(QtTargetAdapter.lower(unit(document)), C.UI_PAGE_NOT_TERMINAL);
  });

  it("requires every data edge to use the direct predecessor's exact name and declared type", () => {
    const indirect = qtDocument();
    logicClone(indirect, "logic2");
    indirect.edges.find(e => e.id === "flow-page")!.target = { nodeId: "logic2", portId: "flow-in" };
    indirect.edges.push(edge("flow-page2", "logic2", "flow-out", "page", "flow-in"));
    expectCode(QtTargetAdapter.lower(unit(indirect)), C.DATA_EDGE_NOT_DIRECT_PREDECESSOR);

    const missing = qtDocument();
    missing.edges = missing.edges.filter(e => e.id !== "data-QString");
    expectCode(QtTargetAdapter.lower(unit(missing)), C.DATA_INPUT_UNBOUND);

    const multiple = qtDocument();
    const duplicate = structuredClone(multiple.edges.find(e => e.id === "data-QVariant")!);
    duplicate.id = "data-QVariant-2";
    multiple.edges.push(duplicate);
    expectCode(QtTargetAdapter.lower(unit(multiple)), C.DATA_INPUT_MULTIPLE_BINDINGS);

    const renamed = qtDocument();
    renamed.nodes.find(n => n.id === "page")!.ports.find(p => p.id === "QString-in")!.name = "Renamed";
    expectCode(QtTargetAdapter.lower(unit(renamed)), C.DATA_EDGE_RENAME_UNSUPPORTED);
  });

  it("does not use Registry compatibility as an implicit Qt conversion", () => {
    const reg = registry({ compatibility: { from: qtType("QString"), to: qtType("int") } });
    const document = qtDocument();
    document.edges.find(e => e.id === "data-int")!.source = { nodeId: "logic", portId: "QString-out" };
    const result = QtTargetAdapter.lower(unit(document, reg));
    expect(result.ok).toBe(false);
    if (!result.ok) {
      expect(codes(result).some(code => code === C.DATA_EDGE_TYPE_MISMATCH || code === C.DATA_EDGE_RENAME_UNSUPPORTED)).toBe(true);
    }
  });

  it.each([
    { codePoint: "U+0085", name: "\u0085", accepted: false },
    { codePoint: "U+FEFF", name: "\uFEFF", accepted: true },
  ])("matches Qt whitespace handling for data port name $codePoint", ({ name, accepted }) => {
    const document = qtDocument();
    document.nodes.find(n => n.id === "logic")!.ports.find(p => p.id === "QString-out")!.name = name;
    document.nodes.find(n => n.id === "page")!.ports.find(p => p.id === "QString-in")!.name = name;
    const result = QtTargetAdapter.lower(unit(document));

    if (!accepted) {
      expectCode(result, C.PORT_NAME_INVALID);
      return;
    }

    if (!result.ok) return fail(result.diagnostics);
    expect(result.value.body.executionSteps[1].inputBindings).toContainEqual(
      expect.objectContaining({ edgeId: "data-QString", name }),
    );
  });

  it("never treats QVariant as a wildcard for an unregistered or non-Qt type", () => {
    const extra = { portName: "object", typeId: qtType("object") };
    expectCode(QtTargetAdapter.lower(unit(qtDocument({ extraType: extra }), registry({ extraType: extra }))), C.DATA_TYPE_UNSUPPORTED);
  });
});
