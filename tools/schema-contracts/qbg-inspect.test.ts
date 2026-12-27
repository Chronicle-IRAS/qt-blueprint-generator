import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { resolve } from "node:path";
import { expect, it } from "vitest";
import { runQbg } from "./qbg-test-utils.js";

const fixtures = resolve(import.meta.dirname, "../../tests/fixtures/blueprint-v2");
const example = resolve(import.meta.dirname, "../../examples/blueprint-v2-readonly");
const trust = resolve(example, "trusted-declarations.json");
const fixture = (name: string) => resolve(fixtures, name + ".json");

it.each([
  ["valid/empty-structural-document", 0, null, null],
  ["invalid/port-direction-enum", 4, "STRUCTURE_INVALID", "/nodes/0/ports/0/direction"],
  ["semantic-only/dangling-endpoint", 5, "NODE_NOT_FOUND", "/edges/0/source"],
] as const)("reports the right validation stage and JSON pointer for %s", async (name, status, code, path) => {
  const result = await runQbg(["validate", fixture(name)]);
  expect(result.status).toBe(status);
  expect(JSON.parse(result.stdout)).toMatchObject({
    ok: !status, exitCode: status,
    data: { page: { limit: 32 }, schemaValid: status !== 4, semanticValid: status === 4 ? null : !status },
  });
  if (code) expect(result.json.diagnostics).toContainEqual(expect.objectContaining({
    code, path, hint: expect.any(String),
  }));
  else expect(result.json.diagnostics).toEqual([]);
}, 20_000);

it("inspects a project without trusting local declarations or dumping opaque payloads", async () => {
  const untrusted = await runQbg(["project", "inspect", example]);
  expect(untrusted.status).toBe(0);
  expect(untrusted.json.data).toMatchObject({ semanticValid: false });
  expect(untrusted.json.data.locks[0]).toMatchObject({ status: "untrusted" });
  expect(untrusted.json.data.nodes[0]).toMatchObject({ kind: "unknown" });

  const result = await runQbg(["project", "inspect", example, "--trust", trust]);
  expect(result.status).toBe(0);
  expect(result.json.data).toMatchObject({
    file: resolve(example, "blueprint.json"), sha256: expect.stringMatching(/^[0-9a-f]{64}$/),
    semanticValid: true, projectId: "descriptor-demo", counts: { units: 2, nodes: 3, edges: 1, channels: 1 },
  });
  expect(result.json.data.locks[0]).toMatchObject({ pluginId: "org.example.pipeline", status: "matched" });
  expect(result.json.data.units[0]).toMatchObject({ id: "main", targetAvailable: true });
  expect(result.json.data.nodes[0]).toMatchObject({ id: "source", sourceIndex: 0, kind: "known" });
  expect(result.stdout).not.toMatch(/sourceText|properties|configuration|settings|温度/);
}, 20_000);

it("describes real trusted ports, direction and provider dependencies", async () => {
  const listed = await runQbg(["plugins", "list"]);
  expect(listed.status).toBe(0);
  expect(listed.json.data.plugins).toContainEqual(expect.objectContaining({ pluginId: "org.blueprint.qt" }));
  const result = await runQbg(["plugins", "describe", "org.blueprint.qt"]);
  expect(result.status).toBe(0);
  const start = result.json.data.nodeDefinitions.find((node: { typeId: string }) => node.typeId === "org.blueprint.qt/start");
  expect(start.ports).toContainEqual(expect.objectContaining({
    id: "flow-out", direction: "out", kind: "control", typeId: "org.blueprint.core/control-flow@1",
  }));
  expect(result.json.data.dependencies).toContainEqual(expect.objectContaining({ pluginId: "org.blueprint.core" }));
  const missing = await runQbg(["plugins", "describe", "org.example.missing"]);
  expect(missing.status).toBe(2);
  expect(missing.json.error.code).toBe("PLUGIN_NOT_FOUND");
}, 25_000);

it("traces unit boundaries and independent channel drivers without reading references", async () => {
  const linked = await runQbg(["topology", fixture("valid/two-independent-driver-bindings")]);
  expect(linked.status).toBe(0);
  expect(linked.json.data.unitDependencies).toContainEqual({
    channelId: "message-channel", sourceUnitId: "desktop-main", targetUnitId: "desktop-peer",
  });
  expect(linked.json.data.channels[0].bridge.endpointDriverBindingIds).toEqual({
    source: ["host-serial"], target: ["peer-serial"],
  });
  expect(linked.json.data.driverBindings).toEqual([
    { id: "host-serial", unitId: "desktop-main", mode: "Snapshot" },
    { id: "peer-serial", unitId: "desktop-peer", mode: "Reference" },
  ]);
  expect(linked.stdout).not.toMatch(/baudRate|locator|serial\.c/);
  const crossing = await runQbg(["topology", fixture("semantic-only/same-target-cross-unit-edge")]);
  expect(crossing.status).toBe(0);
  expect(crossing.json.data.edges[0]).toMatchObject({ id: "cross-unit", crossUnit: true });
  expect(crossing.json.diagnostics).toContainEqual(expect.objectContaining({ code: "EDGE_CROSS_UNIT" }));
}, 20_000);

it("paginates a large untrusted graph and keeps the original source indices", async () => {
  const directory = mkdtempSync(resolve(tmpdir(), "qbg-read-"));
  try {
    const doc = JSON.parse(readFileSync(fixture("valid/single-qt"), "utf8"));
    doc.nodes = Array.from({ length: 26 }, (_, index) => ({ ...doc.nodes[0], id: "n" + index }));
    const limit = "站".repeat(63) + "👩‍💻";
    doc.nodes[0].properties = { name: "数据源 🔍", payload: "hidden-property" };
    doc.nodes[1].properties = { name: limit };
    doc.nodes[2].properties = { name: limit + "hidden-suffix" };
    doc.nodes[3].properties = { name: { nested: "hidden-property" } };
    doc.edges = [];
    writeFileSync(resolve(directory, "blueprint.json"), JSON.stringify(doc));
    const args = ["project", "inspect", directory];
    const first = await runQbg(args);
    expect(first.json.data.page).toMatchObject({ nextOffset: 24, omitted: { nodes: 2 } });
    expect(first.json.data.nodes).toHaveLength(24);
    expect(first.json.data.nodes[0].name).toBe("数据源 🔍");
    expect(first.json.data.nodes[1].name).toBe(limit);
    expect(first.json.data.nodes[1]).not.toHaveProperty("nameTruncated");
    expect(first.json.data.nodes[2]).toMatchObject({ name: limit, nameTruncated: true });
    expect(first.json.data.nodes[3]).not.toHaveProperty("name");
    expect(first.stdout).not.toMatch(/hidden-property|hidden-suffix/);
    const next = await runQbg([...args, "--offset", "24"]);
    expect(next.json.data.nodes).toHaveLength(2);
    expect(next.json.data.nodes[0]).toMatchObject({ id: "n24", sourceIndex: 24 });
    expect(next.json.data.counts.nodes).toBe(26);

    const topology = ["topology", resolve(directory, "blueprint.json")];
    const head = await runQbg(topology);
    expect(head.json.data.page).toMatchObject({ limit: 16, nextOffset: 16, omitted: { nodes: 10 } });
    expect(head.json.data.nodes).toHaveLength(16);
    expect(head.json.data.nodes[2]).toMatchObject({ name: limit, nameTruncated: true });
    expect(head.stdout).not.toMatch(/hidden-property|hidden-suffix/);
    const tail = await runQbg([...topology, "--offset", "16"]);
    expect(tail.json.data.nodes).toHaveLength(10);
    expect(tail.json.data.nodes[0]).toMatchObject({ id: "n16", sourceIndex: 16 });
  } finally {
    rmSync(directory, { recursive: true, force: true });
  }
}, 35_000);
