import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { link, mkdir, mkdtemp, readFile, realpath, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import test, { type TestContext } from "node:test";
import { blueprintTools } from "../src/blueprint/index.ts";
import type { Arguments } from "../src/contracts.ts";
import { ProposalStore } from "../src/patches/index.ts";
import { Workspace } from "../src/workspace/index.ts";

const path = "blueprint/blueprint.json";
const original = "Start at 8 and increment by 20";
const updated = "Start at 8 and increment by 35";
const change = { kind: "node-property", nodeId: "compute", property: "description", value: updated };
const hash = (text: string) => createHash("sha256").update(text).digest("hex");

async function fixture(catalog: "trust" | "pipeline") {
  const doc = JSON.parse(await readFile(new URL("../../../tests/fixtures/p2b-qt-generation/blueprint.json", import.meta.url), "utf8"));
  // This old generation fixture uses placeholder hashes. Create the test
  // project with the editor's actual pinned Qt declarations.
  const trust = new URL("../vendor/qbg/examples/blueprint-v2-editor/" + catalog + ".json", import.meta.url);
  doc.pluginLocks = JSON.parse(await readFile(trust, "utf8")).trustedLocks;
  doc.nodes[1].properties.description = original;
  doc.units[0].settings = { note: "not-for-inspection" };
  return JSON.stringify(doc, null, 2) + "\n";
}

async function setup(t: TestContext, catalog: "trust" | "pipeline" = "trust") {
  const base = await realpath(tmpdir());
  const root = await mkdtemp(join(base, "agent-blueprint-"));
  t.after(async () => {
    assert.equal(dirname(await realpath(root)), base);
    await rm(root, { recursive: true, force: true });
  });
  const workspace = await Workspace.open(root);
  const store = new ProposalStore(workspace);
  t.after(() => store.dispose());
  const tools = blueprintTools(workspace, store);
  async function call(name: string, args: Arguments = {}, signal = new AbortController().signal) {
    const tool = tools.find(item => item.name === name);
    assert.ok(tool);
    const result = await tool.execute(args, { sessionId: "local", taskId: "task", signal });
    assert.ok(result && typeof result === "object");
    return result as Arguments;
  }
  const file = join(root, path);
  const source = await fixture(catalog);
  async function create() {
    await mkdir(join(root, "blueprint"));
    await writeFile(file, source);
  }
  return { root, file, store, source, create, call, tools };
}

test("qbg discovers the bundled catalog and reports a bounded view of the actual project", async t => {
  const { call, tools, source, create, root } = await setup(t);
  assert.deepEqual(tools.filter(tool => tool.access === "propose").map(tool => tool.name), ["propose_blueprint_edit"]);
  assert.equal((await call("list_node_types")).trust, "builtin");
  await assert.rejects(call("inspect_blueprint"), { code: "FILE_NOT_FOUND" });
  await create();
  await writeFile(join(root, "trust.json"), "untrusted catalog");
  const project = await call("inspect_blueprint");
  assert.equal(project.path, path);
  assert.equal(project.sha256, hash(source));
  assert.equal(project.semanticValid, true);
  assert.equal(project.trust, "builtin-legacy");
  assert.ok(Array.isArray(project.nodes) && project.nodes.some(node => node.id === "compute"));
  assert.ok(!JSON.stringify(project).includes("not-for-inspection"));
  const node = await call("inspect_node", { nodeId: "compute" });
  assert.equal(node.description, original);
  assert.equal(node.kind, "known");
  assert.ok(Array.isArray(node.ports) && node.ports.some(port => port.id === "count-out"));
  await assert.rejects(call("inspect_node", { nodeId: "missing" }), { code: "TARGET_UNAVAILABLE" });
  const catalog = await call("list_node_types");
  assert.ok(Array.isArray(catalog.nodeTypes) && catalog.nodeTypes.some(type => type.typeId === node.typeId));
  const graph = await call("inspect_connections");
  assert.ok(Array.isArray(graph.edges) && graph.edges.some(edge =>
    edge.source.nodeId === "compute" && edge.target.nodeId === "result"));
  assert.deepEqual((await call("inspect_connections", { offset: 100 })).edges, []);
  assert.equal((await call("validate_blueprint")).valid, true);
});

test("a qbg edit preserves unrelated text and uses the shared preview and stale-file checks", async t => {
  const { call, source, file, create, store } = await setup(t);
  await create();
  const args = { expectedSha256: hash(source), ops: [change] };
  const proposed = await call("propose_blueprint_edit", args);
  assert.equal(proposed.kind, "blueprint");
  assert.equal(proposed.baseSha256, hash(source));
  assert.equal(proposed.targetSha256, hash(source.replace(original, updated)));
  assert.ok(typeof proposed.diff === "string" && proposed.diff.includes(original) && proposed.diff.includes(updated));
  assert.equal(await readFile(file, "utf8"), source);
  assert.equal(typeof proposed.proposalId, "string");
  const id = String(proposed.proposalId);
  assert.deepEqual(await store.preview(id), proposed);
  const manual = source.replace(original, "A handwritten change");
  await writeFile(file, manual);
  await assert.rejects(call("propose_blueprint_edit", args), { code: "STALE_FILE" });
  await assert.rejects(store.preview(id), { code: "STALE_FILE" });
  assert.equal((await call("inspect_node", { nodeId: "compute" })).description, "A handwritten change");
  assert.equal(await readFile(file, "utf8"), manual);
});

test("validation distinguishes malformed input, schema failures and untrusted locks", async t => {
  const { call, source, root } = await setup(t);
  const file = join(root, "blueprint.json");
  for (const [text, code] of [
    ['{"private-note-no-echo":', "JSON_PARSE_ERROR"],
    ["{}", "SCHEMA_INVALID"],
    [source.replace(/"sha256": "[a-f0-9]+"/, '"sha256": "' + "0".repeat(64) + '"'), "SEMANTIC_INVALID"],
  ]) {
    await writeFile(file, text);
    const result = await call("validate_blueprint");
    assert.equal(result.valid, false);
    assert.equal(result.code, code);
    assert.ok(Array.isArray(result.diagnostics) && result.diagnostics.length);
    assert.ok(!JSON.stringify(result).includes("private-note-no-echo"));
  }
  const args = { expectedSha256: hash(await readFile(file, "utf8")), ops: [change] };
  await assert.rejects(call("propose_blueprint_edit", args), { code: "TARGET_UNAVAILABLE" });
  const duplicate = JSON.parse(source);
  duplicate.nodes[2].id = duplicate.nodes[1].id;
  await writeFile(file, JSON.stringify(duplicate));
  await assert.rejects(call("inspect_node", { nodeId: "compute" }), { code: "TARGET_UNAVAILABLE" });
});

test("paths, untrusted parameters, conflicting projects, cancellation and hard links fail closed", async t => {
  const { root, create, file, source, call } = await setup(t);
  await create();
  for (const args of [{ command: "help" }, { trust: "trust.json" }, { path: "README.md" }, { offset: -1 }])
    await assert.rejects(call("inspect_blueprint", args), { code: "INVALID_ARGUMENTS" });
  await assert.rejects(call("inspect_blueprint", { path: "../blueprint.json" }), { code: "PATH_UNSAFE" });
  await assert.rejects(call("inspect_blueprint", { path: ".private/blueprint.json" }), { code: "SENSITIVE_FILE" });
  await assert.rejects(call("inspect_blueprint", {}, AbortSignal.abort()), { code: "CANCELLED" });
  const expectedSha256 = hash(source);
  for (const ops of [[], [{ ...change, confirm: true }], [{ kind: "apply" }], [{ ...change, property: "script" }]])
    await assert.rejects(call("propose_blueprint_edit", { expectedSha256, ops }), { code: "INVALID_ARGUMENTS" });
  await assert.rejects(call("propose_blueprint_edit", { expectedSha256, ops: [{ ...change, edgeId: "extra" }] }),
    { code: "INVALID_EDIT" });
  await writeFile(join(root, "blueprint.json"), source);
  await assert.rejects(call("inspect_blueprint"), { code: "AMBIGUOUS_BLUEPRINT" });
  assert.equal((await call("inspect_blueprint", { path })).sha256, expectedSha256);
  await link(file, join(root, "same-file.json"));
  await assert.rejects(call("inspect_blueprint", { path }), { code: "PATH_UNSAFE" });
  assert.equal(await readFile(file, "utf8"), source);
});

test("only a separate host approval can publish the exact graph and description changes", async t => {
  const { call, store, create, source, file } = await setup(t, "pipeline");
  await create();
  assert.equal((await call("inspect_blueprint")).trust, "builtin");
  const result = await call("propose_blueprint_edit", {
    expectedSha256: hash(source), ops: [change, { kind: "remove-edge", edgeId: "data-count" }],
  });
  const id = String(result.proposalId);
  const approval = { approved: true as const, baseSha256: hash(source), targetSha256: String(result.targetSha256) };
  await assert.rejects(store.apply(id, { ...approval, targetSha256: hash(source) }), { code: "APPROVAL_REQUIRED" });
  assert.equal(await readFile(file, "utf8"), source);
  await store.apply(id, approval);
  assert.equal(hash(await readFile(file, "utf8")), result.targetSha256);
  assert.equal((await call("validate_blueprint")).valid, true);
  assert.equal((await call("inspect_node", { nodeId: "compute" })).description, updated);
  const { edges } = await call("inspect_connections");
  assert.ok(Array.isArray(edges) && !edges.some(edge => edge.id === "data-count"));
  await assert.rejects(store.apply(id, approval), { code: "PROPOSAL_NOT_FOUND" });
});
