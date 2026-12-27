import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterEach, expect, it, vi } from "vitest";
import { PluginRegistry } from "./plugin-registry.js";
import { apply } from "./qbg-apply.js";
import { parseOps } from "./qbg-apply-ops.js";

vi.setConfig({ testTimeout: 30_000 });
const read = (name: string) => readFileSync(new URL("../../" + name, import.meta.url), "utf8");
// Use the real editor's declared properties and independent locks. The original
// runtime fixture intentionally has no editable property contracts.
const bundle = JSON.parse(read("examples/blueprint-v2-editor/trust.json"));
const fixture = read("tests/fixtures/p2b-qt-generation/blueprint.json")
  .replace("a".repeat(64), bundle.trustedLocks[0].sha256)
  .replace("b".repeat(64), bundle.trustedLocks[1].sha256);
const registry = new PluginRegistry();
expect(registry.register(bundle.descriptors, bundle.trustedLocks).diagnostics).toEqual([]);
const ctx = { bundle, registry, trust: "fixture" };
const hash = (text: string) => createHash("sha256").update(text).digest("hex");
const roots: string[] = [];

async function project(sourceText = fixture) {
  const root = await mkdtemp(join(tmpdir(), "qbg-app-"));
  roots.push(root);
  const file = join(root, "blueprint.json");
  await writeFile(file, sourceText);
  return { file, sourceText, sha256: hash(sourceText) };
}

afterEach(async () => {
  for (const root of roots.splice(0)) await rm(root, { recursive: true, force: true });
});

const add = { kind: "add-node", typeId: "org.blueprint.qt/logic-module", unitId: "main",
  nodeId: "stage", properties: { name: "Stage", description: "Intermediate step" } };
const start = { nodeId: "start", portId: "flow-out" };
const compute = { nodeId: "compute", portId: "flow-in" };
const throughStage = [
  add,
  { kind: "node-property", nodeId: "stage", property: "name", valueLiteral: '"New stage"' },
  { kind: "update-edge", edgeId: "flow-start", from: start, to: { nodeId: "stage", portId: "flow-in" } },
  { kind: "add-edge", edgeId: "extra", from: { nodeId: "stage", portId: "flow-out" }, to: compute },
];

it("resolves ordered IDs and keeps unknown endpoint fields when reconnecting", async () => {
  const raw = fixture.replace('"id": "flow-start"', '"id": "flow-start", "future": 1.2300')
    .replace('"target": {"nodeId": "compute"', '"target": {"layout": [  9007199254740993 ], "nodeId": "compute"');
  const src = await project(raw);
  const preview = await apply(ctx, src, throughStage, { dryRun: true });
  expect(preview.data).toMatchObject({ writeState: "not-written", diff: {
    nodes: { added: ["stage"], modified: [], removed: [] }, edges: { added: ["extra"], modified: ["flow-start"], removed: [] },
  } });
  expect(await readFile(src.file, "utf8")).toBe(raw);
  const saved = await apply(ctx, src, throughStage, { dryRun: false, expectedSha256: src.sha256 });
  const text = await readFile(src.file, "utf8");
  expect(saved.data).toMatchObject({ writeState: "verified", sha256: hash(text) });
  expect(text).toContain('"layout": [  9007199254740993 ], "nodeId": "stage"');
  expect(text).toContain('"future": 1.2300');
  expect(JSON.parse(text).nodes.at(-1).properties.name).toBe("New stage");

  const result = await apply(ctx, { ...src, sourceText: text, sha256: hash(text) }, [
    { kind: "remove-edge", edgeId: "extra" },
    { kind: "update-edge", edgeId: "flow-start", from: start, to: compute },
    { kind: "remove-selection", items: [{ kind: "remove-node", nodeId: "stage", edgeIds: [] }] },
  ], { dryRun: false });
  expect(result.data).toMatchObject({ diff: { nodes: { removed: ["stage"] }, edges: { removed: ["extra"] } } });
  expect(JSON.parse(await readFile(src.file, "utf8"))).toEqual(JSON.parse(raw));
});

it("repairs declared ports, retains metadata and protects referenced ports", async () => {
  const doc = JSON.parse(fixture);
  const node = doc.nodes[1];
  node.ports = node.ports.filter((p: { id: string }) => p.id !== "message-out");
  node.ports.push({ ...node.ports[0], id: "stray" });
  const count = node.ports.find((p: { id: string }) => p.id === "count-out");
  count.direction = "in";
  count.opaque = "keep";
  const src = await project(JSON.stringify(doc));
  const summary = await apply(ctx, src, [
    { kind: "remove-port", nodeId: "compute", portId: "stray" },
    { kind: "add-port", nodeId: "compute", portId: "message-out", name: "Message" },
    { kind: "update-port", nodeId: "compute", portId: "count-out" },
    { kind: "port-name", nodeId: "compute", portId: "count-out", value: "Count" },
  ], { dryRun: false });
  expect(summary.data).toMatchObject({ semanticValid: true, diff: {
    nodes: { modified: ["compute"] }, ports: {
      removed: [{ nodeId: "compute", portId: "stray" }], added: [{ nodeId: "compute", portId: "message-out" }],
      modified: [{ nodeId: "compute", portId: "count-out" }],
    },
  } });
  const text = await readFile(src.file, "utf8");
  expect(JSON.parse(text).nodes[1].ports).toContainEqual({ ...count, direction: "out", name: "Count" });
  for (const op of [
    { kind: "add-port", nodeId: "compute", portId: "invented" },
    { kind: "remove-port", nodeId: "compute", portId: "count-out" },
  ]) {
    await expect(apply(ctx, { ...src, sourceText: text, sha256: hash(text) }, [op], { dryRun: false })).rejects.toMatchObject({ exitCode: 6 });
    expect(await readFile(src.file, "utf8")).toBe(text);
  }
});

it("edits only supplied driver binding fields and rejects a dangling unit", async () => {
  const raw = fixture.replace('"driverBindings": []',
    '"driverBindings": [{"id":"old","unitId":"main","mode":"Snapshot","interfaceContract":-0,"files":[], "extra": 1.233e123}]');
  const src = await project(raw);
  const binding = { id: "new", unitId: "main", mode: "Snapshot", interfaceContract: false, files: [] };
  const result = await apply(ctx, src, [
    { kind: "add-driver-binding", binding },
    { kind: "update-driver-binding", bindingId: "old", changes: { mode: "Reference" } },
  ], { dryRun: false });
  expect(result.data).toMatchObject({ diff: { driverBindings: { added: ["new"], modified: ["old"], removed: [] } } });
  const text = await readFile(src.file, "utf8");
  expect(text).toContain('"mode":"Reference","interfaceContract":-0,"files":[], "extra": 1.233e123');
  const next = { ...src, sourceText: text, sha256: hash(text) };
  const remove = { kind: "remove-driver-binding", bindingId: "new" };
  await expect(apply(ctx, next, [remove, { kind: "update-driver-binding", bindingId: "old", changes: { unitId: "missing" } }],
    { dryRun: false })).rejects.toMatchObject({ exitCode: 5 });
  expect(await readFile(src.file, "utf8")).toBe(text);
  const removed = await apply(ctx, next, [remove], { dryRun: false });
  expect(removed.data).toMatchObject({ diff: { driverBindings: { removed: ["new"] } } });
});

it("compares driver values against exact source decimals for preview and save", async () => {
  const raw = fixture.replace('"driverBindings": []',
    '"driverBindings": [{"id":"old","unitId":"main","mode":"Snapshot","interfaceContract":1.00000000000000001,"files":[], "extra": 1.23400}]');
  const src = await project(raw);
  const ops = [{ kind: "update-driver-binding", bindingId: "old", changes: { interfaceContract: 1 } }];
  const expected = raw.replace("1.00000000000000001", "1");
  const preview = await apply(ctx, src, ops, { dryRun: true });
  expect(preview.data).toMatchObject({
    proposedSha256: hash(expected), writeState: "not-written", diff: { driverBindings: { modified: ["old"] } },
  });
  expect(await readFile(src.file, "utf8")).toBe(raw);
  const saved = await apply(ctx, src, ops, { dryRun: false, expectedSha256: src.sha256 });
  expect(saved.data).toMatchObject({ writeState: "verified", sha256: hash(expected) });
  expect(await readFile(src.file, "utf8")).toBe(expected);
});

it("retains equal escaped scalars and opaque fields even in a mixed batch", async () => {
  const raw = fixture.replace('"P2B Qt Runtime"', '"a\\u0062c"')
    .replace('"Compute"', '"C\\u006fmpute"').replace('"Flow"', '"Fl\\u006fw"')
    .replace('"driverBindings": []', '"driverBindings": [{"id":"old","unitId":"main","mode":"Snapshot",'
      + '"interfaceContract": { "name":"a\\u0062c", "sample":[1.00e0, -0.0] }, "files":[ ]}]');
  const src = await project(raw);
  const title = { kind: "project-name", value: "abc" };
  const ops = [
    title,
    { kind: "node-property", nodeId: "compute", property: "name", value: "Compute" },
    { kind: "port-name", nodeId: "start", portId: "flow-out", value: "Flow" },
    { kind: "update-driver-binding", bindingId: "old", changes: { files: [], interfaceContract: { sample: [1, -0], name: "abc" } } },
  ];
  for (const dryRun of [true, false]) {
    const result = await apply(ctx, src, ops, { dryRun });
    expect(result.data).toMatchObject({
      proposedSha256: src.sha256, writeState: "not-written",
      diff: { projectName: false, nodes: { modified: [] }, ports: { modified: [] }, driverBindings: { modified: [] } },
    });
  }
  await expect(apply(ctx, src, [title, title], { dryRun: true })).rejects.toMatchObject({ code: "OVERLAPPING_EDITS" });
  const changed = { kind: "node-property", nodeId: "compute", property: "description", value: "Other" };
  await apply(ctx, src, [changed, ...ops], { dryRun: false });
  expect(await readFile(src.file, "utf8")).toBe(raw.replace("Produce the runtime values", "Other"));
});

it("patches only changed nested literals when a driver field keeps its shape", async () => {
  const raw = fixture.replace('"driverBindings": []', '"driverBindings": [{"id":"old","unitId":"main","mode":"Snapshot",'
    + '"interfaceContract": { "title":"a\\u0062c", "items":[1.00e0, -0.00, {"n":1.00000000000000001}] }, "files":[ ]}]');
  const src = await project(raw);
  const ops = [{ kind: "update-driver-binding", bindingId: "old", changes: {
    interfaceContract: { items: [1, 0, { n: 1 }], title: "abc" },
  } }];
  const expected = raw.replace("-0.00", "0").replace("1.00000000000000001", "1");
  const preview = await apply(ctx, src, ops, { dryRun: true });
  expect(preview.data).toMatchObject({ proposedSha256: hash(expected), diff: { driverBindings: { modified: ["old"] } } });
  await apply(ctx, src, ops, { dryRun: false });
  expect(await readFile(src.file, "utf8")).toBe(expected);
});

it("aborts the whole batch on conflict or an invalid final operation", async () => {
  const src = await project();
  const edits = [{ kind: "project-name", value: "do not persist" }];
  await expect(apply(ctx, src, [...edits, add, add], { dryRun: false })).rejects.toMatchObject({ exitCode: 6 });
  await expect(apply(ctx, src, [...edits, ...edits], { dryRun: false })).rejects.toMatchObject({ exitCode: 6 });
  await expect(apply(ctx, src, edits, { dryRun: true, expectedSha256: "a".repeat(64) })).rejects.toMatchObject({ exitCode: 6 });
  expect(await readFile(src.file, "utf8")).toBe(src.sourceText);
  const newer = src.sourceText + " ";
  await writeFile(src.file, newer);
  await expect(apply(ctx, src, edits, { dryRun: false })).rejects.toMatchObject({ exitCode: 6, code: "CONFLICT" });
  expect(await readFile(src.file, "utf8")).toBe(newer);
  expect(await readdir(roots[0])).toEqual(["blueprint.json"]);
});

it("never silently rounds a proposed value or accepts duplicate keys", async () => {
  const src = await project();
  for (const raw of [
    '[{"kind":"project-name","value":"first","value":"last"}]',
    '[{"kind":"node-property","sourceIndex":1,"property":"name","value":9007199254740993}]',
    '[{"kind":"node-property","sourceIndex":1,"property":"name","valueLiteral":"1.00000000000000001"}]',
    '[{"kind":"project-name","value":"next","unexpected":null}]',
    '[]',
  ]) {
    await expect(apply(ctx, src, raw, { dryRun: false })).rejects.toMatchObject({ exitCode: 2 });
  }
  expect(await readFile(src.file, "utf8")).toBe(src.sourceText);
});

it("keeps selected deletions within the editor batch limit", () => {
  const items = Array.from({ length: 256 }, (_, i) => ({ kind: "remove-edge", edgeId: "e-" + i }));
  const group = { kind: "remove-selection", items };
  expect(parseOps([group])).toEqual(items);
  expect(() => parseOps([group, { kind: "project-name", value: "Next" }])).toThrow(/256/);
});
