import { createHash } from "node:crypto";
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { expect, it } from "vitest";
import { handleCompileRequest, type CompileReply } from "./blueprint-compile.js";
import { QT_ADAPTER_DIAGNOSTIC_CODES as C } from "./qt-target-adapter.js";
import {
  allPins,
  qtDescriptors,
  qtDocument,
  text,
  withUnrelatedUnit,
  type BlueprintDocument,
} from "./p2-fixtures.js";

const sha256 = (value: string) => createHash("sha256").update(value, "utf8").digest("hex");
const declarations = () => ({ descriptors: qtDescriptors(), trustedLocks: allPins().slice(0, 2) });
const compile = (source: string, expectedSha256 = sha256(source), registry: unknown = declarations()): CompileReply =>
  handleCompileRequest({
    protocolVersion: 2,
    requestId: "p2b-compile",
    operation: "compile",
    sourceText: source,
    expectedSha256,
    registry,
  });

it("compiles the one Qt Unit and returns source-bound digests and target IR", () => {
  const source = text(qtDocument());
  const reply = compile(source);
  expect(reply).toMatchObject({
    protocolVersion: 2,
    requestId: "p2b-compile",
    operation: "compile",
    canGenerate: true,
    result: {
      status: "compiled",
      documentSha256: sha256(source),
      coreIrSha256: expect.stringMatching(/^[a-f0-9]{64}$/),
      unitIrSha256: expect.stringMatching(/^[a-f0-9]{64}$/),
      projectId: "p2-qt",
      projectName: "P2 Qt document",
      targetIR: {
        targetId: "org.blueprint.qt/widgets",
        targetIrVersion: "1.0-draft",
        unitId: "main",
        body: {
          runtimeModel: "linear-widgets-v1",
          controlChain: ["start", "logic", "page", "end"],
        },
      },
    },
  });
  if (!reply.canGenerate) throw new Error("expected a compiled reply");
  expect(reply.result.targetIR.sourceUnitIrSha256).toBe(reply.result.unitIrSha256);
  expect(reply.result.targetIR.body.executionSteps.map(step => step.nodeId)).toEqual(["logic", "page"]);
});

it("rejects a digest mismatch before validating the supplied registry", () => {
  const reply = compile(text(qtDocument()), "0".repeat(64), {
    descriptors: "not-an-array",
    trustedLocks: null,
  });
  expect(reply).toMatchObject({
    canGenerate: false,
    result: { status: "failed", code: "SOURCE_DIGEST_MISMATCH", writeState: "not-written" },
  });
});

it("rejects a trusted-lock conflict with the registry diagnostics", () => {
  const pins = allPins().slice(0, 2).map(pin => ({ ...pin }));
  pins[0].version = "9.9.9";
  const source = text(qtDocument());
  const reply = compile(source, sha256(source), { descriptors: qtDescriptors(), trustedLocks: pins });
  expect(reply.canGenerate).toBe(false);
  if (reply.canGenerate) throw new Error("expected registry rejection");
  expect(reply.result.code).toBe("REGISTRY_INVALID");
  expect(reply.result.writeState).toBe("not-written");
  expect(reply.result.diagnostics.length).toBeGreaterThan(0);
});

it("selects a Unit only when the document declares exactly one", () => {
  const multi = text(withUnrelatedUnit(qtDocument()));
  const multiReply = compile(multi);
  expect(multiReply).toMatchObject({ canGenerate: false, result: { code: "UNIT_SELECTION_UNSUPPORTED" } });

  const emptyUnit: BlueprintDocument = qtDocument();
  emptyUnit.units = [];
  emptyUnit.nodes = [];
  emptyUnit.edges = [];
  emptyUnit.pluginLocks = [];
  const emptyReply = compile(text(emptyUnit));
  expect(emptyReply).toMatchObject({ canGenerate: false, result: { code: "UNIT_SELECTION_UNSUPPORTED" } });
});

it("surfaces precise Qt adapter refusal diagnostics", () => {
  const branch: BlueprintDocument = qtDocument();
  const clone = structuredClone(branch.nodes.find(node => node.id === "logic")!);
  clone.id = "logic2";
  branch.nodes.push(clone);
  branch.edges.push({
    id: "branch", kind: "control",
    source: { nodeId: "start", portId: "flow-out" },
    target: { nodeId: "logic2", portId: "flow-in" },
  });
  const branchReply = compile(text(branch));
  expect(branchReply.canGenerate).toBe(false);
  if (branchReply.canGenerate) throw new Error("expected refusal");
  expect(branchReply.result.code).toBe(C.CONTROL_FLOW_NOT_LINEAR);
  expect(branchReply.result.diagnostics.map(d => d.code)).toContain(C.CONTROL_FLOW_NOT_LINEAR);
  expect(branchReply.result.writeState).toBe("not-written");

  const target = "org.blueprint.qt/other-widgets";
  const unsupported = qtDocument({ targetId: target });
  const registry = { descriptors: qtDescriptors({ targetId: target }), trustedLocks: allPins().slice(0, 2) };
  const targetReply = compile(text(unsupported), undefined, registry);
  expect(targetReply).toMatchObject({ canGenerate: false, result: { code: C.TARGET_UNSUPPORTED } });
});

it("keeps the compile transport memory-only and bounded", () => {
  expect(compile("{}")).toMatchObject({ canGenerate: false, result: { status: "failed", code: "STRUCTURE_INVALID" } });
  expect(handleCompileRequest({
    protocolVersion: 2, requestId: "t", operation: "compile",
    sourceText: 4, expectedSha256: "a".repeat(64), registry: declarations(),
  })).toMatchObject({ canGenerate: false, result: { code: "PROTOCOL_INVALID" } });
  expect(handleCompileRequest({
    protocolVersion: 2, requestId: "t", operation: "compile",
    sourceText: "{}", expectedSha256: "not-a-hash", registry: declarations(),
  })).toMatchObject({ canGenerate: false, result: { code: "PROTOCOL_INVALID" } });
  expect(handleCompileRequest({
    protocolVersion: 2, requestId: "t", operation: "compile",
    sourceText: " ".repeat(8 * 1024 * 1024 + 1), expectedSha256: "a".repeat(64),
    registry: declarations(),
  })).toMatchObject({ canGenerate: false, result: { code: "SOURCE_TOO_LARGE" } });
});

it("compiles through the real relocated CLI, not an in-process shortcut", () => {
  const cwd = fileURLToPath(new URL(".", import.meta.url));
  const runtime = mkdtempSync(resolve(tmpdir(), "p2b-compile-"));
  try {
    const built = spawnSync(process.execPath, [resolve(cwd, "build-reader.mjs"), runtime], {
      encoding: "utf8", timeout: 60000,
    });
    expect(built.status, built.stderr + built.stdout).toBe(0);
    const entry = resolve(runtime, "tools/schema-contracts/blueprint-reader-cli.js");
    const fixture = readFileSync(new URL("../../tests/fixtures/p2b-qt-generation/blueprint.json", import.meta.url), "utf8");
    const trust = JSON.parse(readFileSync(new URL("../../tests/fixtures/p2b-qt-generation/trust.json", import.meta.url), "utf8"));
    const request = {
      protocolVersion: 2,
      requestId: "p2b-cli",
      operation: "compile",
      sourceText: fixture,
      expectedSha256: sha256(fixture),
      registry: trust,
    };
    const reply = spawnSync(process.execPath, [entry], {
      input: JSON.stringify(request), encoding: "utf8", maxBuffer: 40 * 1024 * 1024,
      timeout: 30000, cwd: runtime,
    });
    expect(reply.status, reply.stderr).toBe(0);
    const parsed = JSON.parse(reply.stdout);
    expect(parsed).toMatchObject({
      protocolVersion: 2, requestId: "p2b-cli", operation: "compile", canGenerate: true,
      result: {
        status: "compiled",
        documentSha256: sha256(fixture),
        projectId: "p2b-qt-generation",
        projectName: "P2B Qt Runtime",
        targetIR: { targetId: "org.blueprint.qt/widgets", unitId: "main" },
      },
    });
    expect(parsed.result.targetIR.body.controlChain).toEqual(["start", "compute", "result", "end"]);

    const wrongDigest = spawnSync(process.execPath, [entry], {
      input: JSON.stringify({ ...request, expectedSha256: "0".repeat(64) }),
      encoding: "utf8", timeout: 30000, cwd: runtime,
    });
    expect(JSON.parse(wrongDigest.stdout)).toMatchObject({
      canGenerate: false, result: { status: "failed", code: "SOURCE_DIGEST_MISMATCH", writeState: "not-written" },
    });
  } finally {
    rmSync(runtime, { recursive: true, force: true });
  }
}, 90000);
