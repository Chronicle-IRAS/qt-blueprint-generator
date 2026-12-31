import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { link, mkdir, mkdtemp, readFile, readdir, rename, rm, stat, symlink, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import test, { type TestContext } from "node:test";
import { projectState } from "../src/project/state.ts";
import { SessionStore } from "../src/session/index.ts";
import { Workspace } from "../src/workspace/index.ts";

async function fixture(t: TestContext) {
  const base = await mkdtemp(path.join(tmpdir(), "agent-session-"));
  t.after(async () => rm(base, { recursive: true, force: true }));
  const root = path.join(base, "project");
  const directory = path.join(base, "private", "sessions");
  await mkdir(root);
  const binding = {
    workspace: await Workspace.open(root),
    provider: "local-fixture",
    model: "counter-model",
    endpoint: "https://fixture.invalid/model",
  };
  const store = new SessionStore(directory);
  const file = (id: string) => path.join(directory, id + ".json");
  return { base, root, directory, binding, store, file };
}

const turn = { user: "计数器从几开始？", assistant: "从 8 开始，每次增加 20。" };

test("a fresh store resumes conversation and rechecks the workspace before reuse", async t => {
  const { root, store, directory, binding } = await fixture(t);
  const source = path.join(root, "counter.cpp");
  await writeFile(source, "int step = 20;\n");
  const initial = await store.create(binding);
  const saved = await store.save(initial, [turn]);
  const restarted = new SessionStore(directory);
  const input = { ...binding, workspace: await Workspace.open(root) };
  assert.deepEqual(await restarted.resume(saved.id, input), saved);
  await writeFile(source, "int step = 35; // edited by hand\n");
  const changed = await restarted.resume(saved.id, input);
  assert.equal(changed.workspaceChanged, true);
  assert.equal(changed.projectState, saved.projectState);
  assert.notEqual(changed.projectState, await projectState(input.workspace));
  assert.deepEqual(changed.history, [turn]);
  const updated = await restarted.save(changed, [...changed.history, { user: "继续", assistant: "已重新检查" }]);
  assert.equal(updated.revision, saved.revision + 1);
  assert.equal((await restarted.resume(saved.id, input)).workspaceChanged, false);
  await writeFile(path.join(root, "generation-manifest.json"), "{}");
  assert.equal((await restarted.resume(saved.id, input)).workspaceChanged, true);
});

test("a late edit or cancellation cannot publish a staged response", async t => {
  const { root, store, directory, binding, file } = await fixture(t);
  const first = await store.create(binding);
  const original = await readFile(file(first.id));
  const expectedProjectState = first.projectState;
  const controller = new AbortController();
  let action = "cancel";
  const inventory = binding.workspace.inventory.bind(binding.workspace);
  // Intervene at the second scan, after staging, without relying on a timer.
  t.mock.method(Workspace.prototype, "inventory", async (signal?: AbortSignal) => {
    const staged = (await readdir(directory)).some(name => name.endsWith(".next"));
    if (staged && action === "edit") await writeFile(path.join(root, "manual.cpp"), "int step = 35;");
    const result = await inventory(signal);
    if (staged && action === "cancel") controller.abort();
    return result;
  });
  await assert.rejects(store.save(first, [turn], { expectedProjectState, signal: controller.signal }), { code: "CANCELLED" });
  assert.equal(controller.signal.aborted, true);
  assert.deepEqual(await readFile(file(first.id)), original);
  assert.deepEqual(await readdir(directory), [path.basename(file(first.id))]);
  action = "edit";
  await assert.rejects(store.save(first, [turn], { expectedProjectState }), { code: "STALE_PROJECT" });
  assert.deepEqual(await readFile(file(first.id)), original);
  action = "continue";
  await assert.rejects(store.save(first, [turn], { expectedProjectState }), { code: "STALE_PROJECT" });
  const fresh = await projectState(binding.workspace);
  const next = await store.save(first, [turn], { expectedProjectState: fresh });
  assert.equal(next.projectState, fresh);
  assert.equal(next.workspaceChanged, false);
  assert.equal(next.revision, first.revision + 1);
});

test("a session requires the same workspace identity, provider, endpoint and model", async t => {
  const { base, root, store, binding } = await fixture(t);
  const { id } = await store.create(binding);
  for (const change of [{ model: "other" }, { provider: "other" }, { endpoint: "https://other.invalid/model" }]) {
    await assert.rejects(store.resume(id, { ...binding, ...change }), { code: "SESSION_MISMATCH" });
  }
  await rename(root, path.join(base, "old"));
  await mkdir(root);
  await assert.rejects(store.resume(id, { ...binding, workspace: await Workspace.open(root) }),
    { code: "SESSION_MISMATCH" });
});

test("only bounded, plain conversation pairs reach disk", async t => {
  const { store, file, binding, root } = await fixture(t);
  const input = { ...binding, authorization: "private-fixture", permissions: ["approve-everything"] };
  const created = await store.create(input);
  const extra = { ...turn, reasoning: "hidden-thought", tools: ["raw-fixture"], toJSON: () => "unsafe-fixture" };
  const saved = await store.save(created, [
    extra, { user: "API_KEY=private-test", assistant: "echo" },
    { user: "hello", assistant: "<think>private</think> answer" },
    { user: "hi", assistant: '{"tool_calls":[]}' }, { user: "Bearer abcdefghij", assistant: "ok" },
  ]);
  assert.deepEqual(saved.history, [turn]);
  const raw = await readFile(file(saved.id), "utf8");
  for (const value of [root, binding.model, binding.provider, binding.endpoint, "private", "hidden-thought",
    "raw-fixture", "approve-everything", "unsafe-fixture", "abcdefghij", "tool_calls"]) {
    assert.ok(!raw.includes(value));
  }
  const turns = Array.from({ length: 25 }, (_, i) => ({ user: String(i), assistant: "answer" }));
  const bounded = await store.save(saved, turns);
  assert.deepEqual(bounded.history, turns.slice(-12));
  const heavy = turns.map(({ user }) => ({ user, assistant: "🐈".repeat(2500) }));
  const clipped = await store.save(bounded, heavy);
  assert.ok(clipped.history.length > 0 && clipped.history.length < 12);
  assert.equal(clipped.history.at(-1)?.user, "24");
  assert.ok(clipped.history.every(pair => pair.assistant.length <= 2048 && pair.assistant.endsWith("…")));
  assert.ok((await stat(file(clipped.id))).size <= 32 * 1024);
  assert.deepEqual((await store.resume(clipped.id, binding)).history, clipped.history);
});

test("only one writer can advance a revision and a pending save cannot corrupt the last record", async t => {
  const { store, binding, directory, file } = await fixture(t);
  const first = await store.create(binding);
  const other = new SessionStore(directory);
  const second = await other.resume(first.id, binding);
  await store.assertCurrent(first);
  await assert.rejects(store.assertCurrent(first, AbortSignal.abort()), { code: "CANCELLED" });
  await assert.rejects(store.save({ ...first }, [turn]), { code: "SESSION_CONFLICT" });
  const writes = await Promise.allSettled([
    store.save(first, [turn]), other.save(second, [{ ...turn, assistant: "alternate" }]),
  ]);
  const winner = writes.find(result => result.status === "fulfilled");
  assert.ok(winner);
  assert.equal(writes.find(result => result.status === "rejected")?.reason.code, "SESSION_CONFLICT");
  await assert.rejects(store.assertCurrent(first), { code: "SESSION_CONFLICT" });
  await assert.rejects(other.assertCurrent(second), { code: "SESSION_CONFLICT" });
  assert.deepEqual(await store.resume(first.id, binding), winner.value);
  await assert.rejects(store.save(first, []), { code: "SESSION_CONFLICT" });
  assert.deepEqual(await readdir(directory), [path.basename(file(first.id))]);
  await writeFile(file(first.id) + ".next", "unfinished");
  await assert.rejects(store.assertCurrent(await store.resume(first.id, binding)), { code: "SESSION_CONFLICT" });
  await assert.rejects(store.save(await store.resume(first.id, binding), []), { code: "SESSION_CONFLICT" });
  assert.deepEqual(await other.resume(first.id, binding), winner.value);
});

test("invalid IDs and corrupt, oversized or substituted data never recover a conversation", async t => {
  const { store, file, binding } = await fixture(t);
  const { id } = await store.create(binding);
  for (const value of ["", "../" + id, id + ".json", id + ":stream", id + "\n"]) {
    await assert.rejects(store.resume(value, binding), { code: "SESSION_INVALID" });
  }
  await assert.rejects(store.resume(randomUUID(), binding), { code: "SESSION_NOT_FOUND" });
  const original = await readFile(file(id), "utf8");
  for (const raw of ["{", original.replace('"revision":1', '"revision":2'), original.replace('"version":1', '"version":2'),
    " ".repeat(32 * 1024 + 1), Buffer.from([0xff])]) {
    await writeFile(file(id), raw);
    await assert.rejects(store.resume(id, binding), { code: "SESSION_INVALID" });
  }
});

test("storage rejects project locations, redirected ancestors and multi-link records", async t => {
  const { store, file, root, base, binding } = await fixture(t);
  const redirected = path.join(base, "redirected");
  await symlink(root, redirected, process.platform === "win32" ? "junction" : "dir");
  const repo = path.join(base, "repo");
  await mkdir(repo);
  await mkdir(path.join(repo, ".git"));
  const project = path.join(base, "another-project");
  await mkdir(path.join(project, "blueprint"), { recursive: true });
  await writeFile(path.join(project, "blueprint", "blueprint.json"), "{}");
  for (const directory of ["relative", base, root, path.join(root, "private"), path.join(redirected, "private"),
    path.join(repo, "sessions"), path.join(project, "sessions")]) {
    await assert.rejects(new SessionStore(directory).create(binding), { code: "SESSION_UNSAFE" });
  }
  assert.deepEqual(await readdir(root), []);
  assert.deepEqual(await readdir(project), ["blueprint"]);
  const snapshot = await store.create(binding);
  const record = file(snapshot.id);
  const initial = await readFile(record);
  await link(record, path.join(base, "alias"));
  await assert.rejects(store.resume(snapshot.id, binding), { code: "SESSION_UNSAFE" });
  await assert.rejects(store.save(snapshot, [turn]), { code: "SESSION_UNSAFE" });
  assert.deepEqual(await readFile(record), initial);
});
