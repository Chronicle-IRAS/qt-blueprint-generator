import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test, type TestContext } from "node:test";
import { createPatchTools, ProposalStore, type ProposalView } from "../src/patches/index.ts";
import { unifiedDiff } from "../src/patches/diff.ts";
import { MAX_FILE_BYTES, Workspace } from "../src/workspace/index.ts";

const source = "int count = 8;\r\nint step = 20;\r\n// handwritten ⚙";
const target = source.replace("20", "35");
const sha = (text: string) => createHash("sha256").update(text).digest("hex");
const ctx = { sessionId: "local", taskId: "edit", signal: new AbortController().signal };
const args = { path: "counter.cpp", baseSha256: sha(source), oldText: "step = 20", newText: "step = 35" };

function approval(view: ProposalView) {
  return { approved: true as const, baseSha256: view.baseSha256, targetSha256: view.targetSha256 };
}

async function fixture(t: TestContext) {
  const root = await mkdtemp(join(tmpdir(), "qbg-patches-"));
  t.after(() => rm(root, { recursive: true, force: true }));
  const file = join(root, args.path);
  await writeFile(file, source);
  const workspace = await Workspace.open(root);
  const store = new ProposalStore(workspace);
  t.after(() => store.dispose());
  return { root, file, store, workspace };
}

test("model tools only preview, host approval binds both digests and is consumed once", async t => {
  const { store, workspace, file } = await fixture(t);
  const tools = createPatchTools(store);
  assert.deepEqual(tools.map(tool => [tool.name, tool.access]), [["propose_patch", "propose"], ["preview_diff", "read"]]);
  const view = await tools[0]!.execute(args, ctx) as ProposalView;
  const { proposalId } = view;
  assert.ok(Object.isFrozen(view));
  assert.deepEqual(view, {
    proposalId, kind: "patch", path: args.path, baseSha256: sha(source), targetSha256: sha(target),
    diff: "--- a/counter.cpp\n+++ b/counter.cpp\n@@ -1,3 +1,3 @@\n" +
      " int count = 8;\r\n-int step = 20;\r\n+int step = 35;\r\n // handwritten ⚙\n\\ No newline at end of file\n",
  });
  assert.deepEqual(await tools[1]!.execute({ proposalId }, ctx), view);
  await assert.rejects(tools[1]!.execute({ proposalId, approved: true }, ctx), { code: "INVALID_ARGUMENTS" });
  const another = new ProposalStore(workspace);
  await assert.rejects(another.preview(proposalId), { code: "PROPOSAL_NOT_FOUND" });
  another.dispose();
  const approved = approval(view);
  for (const bad of [{ approved: false }, { baseSha256: sha("wrong") }, { targetSha256: sha("wrong") },
    { proposalId: "different" }]) {
    await assert.rejects(store.apply(proposalId, { ...approved, ...bad } as typeof approved),
      { code: "APPROVAL_REQUIRED" });
  }
  assert.equal(await readFile(file, "utf8"), source);
  const first = store.apply(proposalId, approved);
  await assert.rejects(store.apply(proposalId, approved), { code: "PROPOSAL_NOT_FOUND" });
  assert.deepEqual(await first, { path: args.path, sha256: sha(target) });
  assert.equal(await readFile(file, "utf8"), target);
});

test("exact fragment matching rejects absent, overlapping, invalid and protected edits", async t => {
  const { store, file, root } = await fixture(t);
  const [propose] = createPatchTools(store);
  for (const bad of [{ approved: true }, { oldText: "" }, { oldText: 1 }, { newText: null },
    { baseSha256: "not-a-digest" }, { newText: "\ud800" }, { newText: "x".repeat(8193) }]) {
    await assert.rejects(propose!.execute({ ...args, ...bad }, ctx), { code: "INVALID_ARGUMENTS" });
  }
  for (const path of ["../counter.cpp", "trust.json", "blueprint/blueprint.json", ".qbg-manifest.json"]) {
    await assert.rejects(store.proposePatch({ ...args, path }), { code: "PATH_UNSAFE" });
  }
  await assert.rejects(store.proposePatch({ ...args, path: "missing.cpp" }), { code: "FILE_NOT_FOUND" });
  await assert.rejects(store.proposePatch({ ...args, oldText: "missing" }), { code: "PATCH_MISMATCH" });
  await assert.rejects(store.proposePatch({ ...args, oldText: "int " }), { code: "PATCH_MISMATCH" });
  await assert.rejects(store.proposePatch({ ...args, newText: args.oldText }), { code: "NO_CHANGES" });
  await assert.rejects(store.proposePatch({ ...args, newText: "\0" }), { code: "ENCODING_INVALID" });
  assert.equal(await readFile(file, "utf8"), source);

  const path = "src/counter.cpp";
  await mkdir(join(root, "src"));
  await writeFile(join(root, path), source);
  const view = await store.proposePatch({ ...args, path });
  await writeFile(join(root, ".qbg-manifest.json"), JSON.stringify({ generated: { [path]: sha(source) } }));
  await assert.rejects(store.proposePatch({ ...args, path }), { code: "PATH_UNSAFE" });
  await assert.rejects(store.preview(view.proposalId), { code: "PATH_UNSAFE" });
  await assert.rejects(store.apply(view.proposalId, approval(view)), { code: "PATH_UNSAFE" });
  assert.equal(await readFile(join(root, path), "utf8"), source);

  await writeFile(file, "aaa");
  await assert.rejects(store.proposePatch({ ...args, oldText: "aa", baseSha256: sha("aaa") }),
    { code: "PATCH_MISMATCH" });
});

test("an unrelated manual edit invalidates the preview and approval, then survives a fresh patch", async t => {
  const { store, file } = await fixture(t);
  const view = await store.proposePatch(args);
  const reviewed = approval(await store.preview(view.proposalId));
  const manual = source + "\r\nlogCount(count);";
  await writeFile(file, manual);
  await assert.rejects(store.preview(view.proposalId), { code: "STALE_FILE" });
  await assert.rejects(store.apply(view.proposalId, reviewed), { code: "STALE_FILE" });
  await assert.rejects(store.apply(view.proposalId, reviewed), { code: "PROPOSAL_NOT_FOUND" });
  await assert.rejects(store.proposePatch(args), { code: "STALE_FILE" });
  assert.equal(await readFile(file, "utf8"), manual);
  const fresh = await store.proposePatch({ ...args, baseSha256: sha(manual) });
  await store.apply(fresh.proposalId, approval(fresh));
  assert.equal(await readFile(file, "utf8"), manual.replace("20", "35"));
});

test("the trusted blueprint adapter must supply the exact snapshot and uses the same approval flow", async t => {
  const { store, root } = await fixture(t);
  const path = "blueprint/blueprint.json";
  const before = '{\n  "step": 20\n}\n';
  const after = before.replace("20", "35");
  await mkdir(join(root, "blueprint"));
  await writeFile(join(root, path), before);
  const input = { kind: "blueprint" as const, path, before, after, baseSha256: sha(before) };
  await assert.rejects(store.register({ ...input, before: after }), { code: "STALE_FILE" });
  await assert.rejects(store.register({ ...input, path: args.path }), { code: "PATH_UNSAFE" });
  await assert.rejects(store.register({ ...input, after: "x".repeat(MAX_FILE_BYTES + 1) }),
    { code: "FILE_TOO_LARGE" });
  const view = await store.register(input);
  assert.equal(view.kind, "blueprint");
  assert.match(view.diff, /-  "step": 20\n\+  "step": 35\n/);
  assert.equal(await readFile(join(root, path), "utf8"), before);
  const preview = await store.preview(view.proposalId);
  await store.apply(preview.proposalId, approval(preview));
  assert.equal(await readFile(join(root, path), "utf8"), after);
});

test("JSON escaping cannot register a preview beyond the tool result limit", async t => {
  const { store, file } = await fixture(t);
  const before = "\\".repeat(32700) + "20\n";
  await writeFile(file, before);
  const diff = unifiedDiff(args.path, before, before.replace("20", "35"));
  assert.ok(Buffer.byteLength(diff) < 64 * 1024);
  await assert.rejects(store.proposePatch({ ...args, oldText: "20", newText: "35", baseSha256: sha(before) }),
    { code: "PROPOSAL_LIMIT" });
  assert.equal(await readFile(file, "utf8"), before);
});

test("session limits, cancellation and disposal keep unapproved edits off disk", async t => {
  const { store, file } = await fixture(t);
  const first = await store.proposePatch(args);
  let last = first;
  for (let index = 0; index < 16; index++) last = await store.proposePatch({ ...args, newText: String(index) });
  await assert.rejects(store.preview(first.proposalId), { code: "PROPOSAL_NOT_FOUND" });
  const cancelled = AbortSignal.abort();
  await assert.rejects(store.proposePatch(args, cancelled), { code: "CANCELLED" });
  await assert.rejects(store.preview(last.proposalId, cancelled), { code: "CANCELLED" });
  await assert.rejects(store.apply(last.proposalId, approval(last), cancelled), { code: "CANCELLED" });
  const pending = store.proposePatch(args);
  store.dispose();
  await assert.rejects(pending, { code: "CANCELLED" });
  await assert.rejects(store.apply(last.proposalId, approval(last)), { code: "CANCELLED" });
  assert.equal(await readFile(file, "utf8"), source);
});

test("unified diffs use correct ranges, preserve distant context and reject oversized previews", () => {
  const middle = Array.from({ length: 12 }, (_, i) => String(i + 1) + "\n").join("");
  assert.equal(unifiedDiff("a.cpp", middle, "zero\n" + middle.replace("12\n", "last\n")),
    "--- a/a.cpp\n+++ b/a.cpp\n@@ -1,3 +1,4 @@\n+zero\n 1\n 2\n 3\n" +
    "@@ -9,4 +10,4 @@\n 9\n 10\n 11\n-12\n+last\n");
  assert.equal(unifiedDiff("a.cpp", "only\n", ""), "--- a/a.cpp\n+++ b/a.cpp\n@@ -1,1 +0,0 @@\n-only\n");
  const many = "a\n".repeat(4096);
  assert.match(unifiedDiff("a.cpp", many, many + "b\n"), /@@ -4094,3 \+4094,4 @@/);
  assert.throws(() => unifiedDiff("a.cpp", many, ""), { code: "PROPOSAL_LIMIT" });
  assert.throws(() => unifiedDiff("a.cpp", "a".repeat(65536), "b"), { code: "PROPOSAL_LIMIT" });
});
