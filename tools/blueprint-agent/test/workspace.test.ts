import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { test, type TestContext } from "node:test";
import { AgentError } from "../src/contracts.ts";
import {
  assertEditablePath, isQtManifest, MAX_FILE_BYTES, MAX_FILES, rejectNativeReparsePoints, Workspace,
} from "../src/workspace/index.ts";

function fixture(t: TestContext) {
  const base = fs.mkdtempSync(path.join(os.tmpdir(), "agent-workspace-"));
  const root = path.join(base, "project");
  fs.mkdirSync(root);
  t.after(() => fs.rmSync(base, { recursive: true, force: true }));
  const file = (name: string) => path.join(root, name);
  function write(name: string, data: string | Buffer) {
    const target = file(name);
    fs.mkdirSync(path.dirname(target), { recursive: true });
    fs.writeFileSync(target, data);
    return target;
  }
  return { base, root, file, write };
}

function failure(code: string) {
  return (error: unknown) => error instanceof AgentError && error.code === code;
}

const source = "src/modules/logic/implementation/logic.cpp";
const initial = "// 手写\r\nint initial = 8;\r\nint step = 20;\r\n";
const revised = initial.replace("20", "35");

test("read and inventory preserve exact UTF-8 bytes and stable directory identities", async t => {
  const { root, write } = fixture(t);
  write(source, initial);
  write("目录/组件 1.hpp", "#pragma once\n");
  write("generation-manifest.json", "{}");
  write("generated/.qbg-manifest.json", "{}");
  const ws = await Workspace.open(root);
  const a = await ws.read(source);
  const inventory = await ws.inventory();
  assert.deepEqual(inventory.map(item => item.path), [
    "generated/.qbg-manifest.json", "generation-manifest.json", source, "目录/组件 1.hpp",
  ].sort());
  assert.equal((await ws.read("generated/.qbg-manifest.json")).text, "{}");
  assert.equal((await ws.read("目录/组件 1.hpp")).text, "#pragma once\n");
  assert.equal(inventory.find(item => item.path === source)?.identity, a.identity);
  assert.equal(inventory.find(item => item.path === source)?.modified, a.modified);
  assert.equal(a.text, initial);
  assert.equal(a.bytes, Buffer.byteLength(initial));
  assert.equal(a.sha256, createHash("sha256").update(initial).digest("hex"));
  assert.equal((await Workspace.open(root)).identity, ws.identity);
  assert.ok(Object.isFrozen(a));
  await ws.assertCurrent(a);
});

test("reject path aliases, device paths, ambiguous Unicode and traversal before opening", async t => {
  const { root, write } = fixture(t);
  write("normal.cpp", initial);
  const ws = await Workspace.open(root);
  for (const name of ["", ".", "..", "s/../normal.cpp", "/normal.cpp", "./normal.cpp", "src//x",
    "dir\\x", "\\\\server\\root", "\\\\?\\C:\\tmp", "C:/normal.cpp", "D:file", "normal.cpp:stream",
    "NUL.txt", "com1.cpp", "COM¹", "a/LPT9.h", "con .cpp", "file.", "normal.cpp ", "file~1.cpp",
    "file\u0000", "file\u202e", "file\ud800", "file\n", "foo?bar", "foo*bar"])
    await assert.rejects(ws.read(name), failure("PATH_UNSAFE"), name);
  await assert.rejects(ws.read("absent.cpp"), failure("FILE_NOT_FOUND"));
  await assert.rejects(Workspace.open("relative"), failure("PATH_UNSAFE"));
  await assert.rejects(Workspace.open(path.parse(root).root), failure("PATH_UNSAFE"));
  await assert.rejects(Workspace.open(root + path.sep + ".."), failure("PATH_UNSAFE"));
});

test("keep private paths out of lists and reject embedded secrets without echoing content", async t => {
  const { root, write } = fixture(t);
  const names = [".env", ".env.local", ".git/config", ".aws/credentials", ".ssh/id_rsa", "id_ed25519",
    ".blueprint-agent/session.json", "credentials.json", "secret.yaml", "api-key.txt", "private.pem",
    "cert.pfx", "TOKEN.json", "settings.local.json", "config.toml", "appsettings.Production.json",
    "service-account.json", "generation-manifest.json/hide.cpp", "import-manifest.json/hide.cpp", "CMakeUserPresets.json", "node_modules/a.js", "candidates/file.cpp"];
  names.push("prefix-sk-" + "z".repeat(24) + ".txt", "ghp_" + "p".repeat(24) + "/main.cpp");
  for (const name of names) write(name, "excluded");
  const ws = await Workspace.open(root);
  assert.deepEqual(await ws.list(), []);
  for (const name of names) await assert.rejects(ws.read(name), failure("SENSITIVE_FILE"), name);
  const fake = "synthetic-placeholder";
  write("startup.txt", "export USER_API_KEY=" + fake);
  await assert.rejects(ws.read("startup.txt"), failure("SENSITIVE_FILE"));
  write("data.json", JSON.stringify({ apiKey: fake }));
  await assert.rejects(ws.read("data.json"), error =>
    failure("SENSITIVE_FILE")(error) && !String(error).includes(fake) && !String(error).includes(root));
});

test("strict encoding and byte bounds also apply to approved writes", async t => {
  const { root, write } = fixture(t);
  const full = "a".repeat(MAX_FILE_BYTES);
  const file = write("valid.cpp", full);
  write("oversized.cpp", full + "x");
  write("invalid.cpp", Buffer.from([0xc0, 0xaf]));
  write("null.cpp", "hi\0there");
  write("bom.cpp", "\ufefftest");
  const ws = await Workspace.open(root);
  const snapshot = await ws.read("valid.cpp");
  assert.equal(snapshot.bytes, MAX_FILE_BYTES);
  assert.ok(!(await ws.list()).includes("oversized.cpp"));
  await assert.rejects(ws.read("oversized.cpp"), failure("FILE_TOO_LARGE"));
  for (const name of ["invalid.cpp", "null.cpp", "bom.cpp"])
    await assert.rejects(ws.read(name), failure("ENCODING_INVALID"));
  await assert.rejects(ws.applyApproved(snapshot, "\ud800", true), failure("ENCODING_INVALID"));
  await assert.rejects(ws.applyApproved(snapshot, full + "中", true), failure("FILE_TOO_LARGE"));
  await assert.rejects(ws.applyApproved(snapshot, 'password="synthetic"', true), failure("SENSITIVE_FILE"));
  assert.equal(fs.readFileSync(file, "utf8"), full);
});

test("links never authorize a different file, folder, root or subsequent write", async t => {
  const { root, base, file, write } = fixture(t);
  const external = path.join(base, "outside");
  fs.mkdirSync(external);
  fs.writeFileSync(path.join(external, "outside.cpp"), "outside");
  fs.symlinkSync(external, file("linked"), process.platform === "win32" ? "junction" : "dir");
  const original = write("initial.cpp", initial);
  const ws = await Workspace.open(root);
  const snapshot = await ws.read("initial.cpp");
  fs.linkSync(original, file("second.cpp"));
  if (process.platform === "win32")
    await assert.rejects(rejectNativeReparsePoints([root, file("linked"), original]), failure("PATH_UNSAFE"));
  await assert.rejects(Workspace.open(file("linked")), failure("PATH_UNSAFE"));
  await assert.rejects(ws.read("linked/outside.cpp"), failure("PATH_UNSAFE"));
  await assert.rejects(ws.read("second.cpp"), failure("PATH_UNSAFE"));
  await assert.rejects(ws.applyApproved(snapshot, revised, true), failure("PATH_UNSAFE"));
  if (process.platform !== "win32") {
    fs.symlinkSync(path.join(external, "outside.cpp"), file("alias.cpp"));
    await assert.rejects(ws.read("alias.cpp"), failure("PATH_UNSAFE"));
  }
  assert.deepEqual(await ws.list(), []);
  assert.equal(fs.readFileSync(original, "utf8"), initial);
  fs.renameSync(file("linked"), file("src"));
  write("blueprint/blueprint.json", "{}");
  const blueprint = await ws.read("blueprint/blueprint.json");
  await assert.rejects(ws.assertEditable(blueprint, undefined, "blueprint"), failure("PATH_UNSAFE"));
  assert.equal(fs.readFileSync(path.join(external, "outside.cpp"), "utf8"), "outside");
});

test("a replacement root does not inherit the original authorization", async t => {
  const { root, base, write } = fixture(t);
  write("file.cpp", initial);
  const ws = await Workspace.open(root);
  const snapshot = await ws.read("file.cpp");
  fs.renameSync(root, path.join(base, "previous"));
  write("file.cpp", initial);
  await assert.rejects(ws.assertRoot(), failure("STALE_WORKSPACE"));
  await assert.rejects(ws.list(), failure("STALE_WORKSPACE"));
  await assert.rejects(ws.applyApproved(snapshot, revised, true), failure("STALE_WORKSPACE"));
  assert.notEqual((await Workspace.open(root)).identity, ws.identity);
});

test("scope approval to an existing snapshot and preserve every other file", async t => {
  const { root, write } = fixture(t);
  const target = write(source, initial);
  const untouched = write("notes.txt", "unchanged");
  const ws = await Workspace.open(root);
  const snapshot = await ws.read(source);
  await assert.rejects(ws.applyApproved(snapshot, revised, false), failure("APPROVAL_REQUIRED"));
  await assert.rejects(ws.applyApproved({ ...snapshot }, revised, true), failure("STALE_FILE"));
  const foreign = await Workspace.open(root);
  await assert.rejects(foreign.applyApproved(snapshot, revised, true), failure("STALE_FILE"));
  const after = await ws.applyApproved(snapshot, revised, true);
  assert.equal(after.text, revised);
  await ws.assertCurrent(after);
  await assert.rejects(ws.assertCurrent(snapshot), failure("STALE_FILE"));
  assert.equal(fs.readFileSync(target, "utf8"), revised);
  assert.equal(fs.readFileSync(untouched, "utf8"), "unchanged");
  assert.deepEqual(fs.readdirSync(path.dirname(target)), ["logic.cpp"]);
});

test("reject manual edits and same-byte replacements of a file or parent", async t => {
  const { root, file, write } = fixture(t);
  const name = "src/logic.cpp";
  const target = write(name, initial);
  const ws = await Workspace.open(root);
  const old = await ws.read(name);
  write(name, initial + "// user edit");
  await assert.rejects(ws.applyApproved(old, revised, true), failure("STALE_FILE"));
  assert.equal(fs.readFileSync(target, "utf8"), initial + "// user edit");
  const next = await ws.read(name);
  fs.renameSync(target, file("backup.cpp"));
  write(name, next.text);
  await assert.rejects(ws.applyApproved(next, revised, true), failure("STALE_FILE"));
  const current = await ws.read(name);
  fs.renameSync(file("src"), file("older"));
  fs.mkdirSync(file("src"));
  fs.renameSync(file("older/logic.cpp"), target);
  await assert.rejects(ws.applyApproved(current, revised, true), failure("STALE_FILE"));
  assert.equal(fs.readFileSync(target, "utf8"), next.text);
});

test("two pending approvals from the same baseline cannot both commit", async t => {
  const { root, write } = fixture(t);
  const target = write(source, initial);
  const ws = await Workspace.open(root);
  const snapshot = await ws.read(source);
  const changes = [revised, initial.replace("20", "55")];
  const results = await Promise.allSettled(changes.map(text => ws.applyApproved(snapshot, text, true)));
  assert.equal(results.filter(r => r.status === "fulfilled").length, 1);
  assert.ok(changes.includes(fs.readFileSync(target, "utf8")));
  assert.deepEqual(fs.readdirSync(path.dirname(target)), ["logic.cpp"]);
});

test("a cancellation during staging does not publish the candidate", async t => {
  const { root, write } = fixture(t);
  const target = write(source, initial);
  const ws = await Workspace.open(root);
  const snapshot = await ws.read(source);
  const cancel = new AbortController();
  const sync = fs.fsyncSync;
  t.mock.method(fs, "fsyncSync", (fd: number) => { sync(fd); cancel.abort(); });
  await assert.rejects(ws.applyApproved(snapshot, revised, true, cancel.signal), failure("CANCELLED"));
  assert.deepEqual(fs.readdirSync(path.dirname(target)), ["logic.cpp"]);
  assert.equal(fs.readFileSync(target, "utf8"), initial);
  await assert.rejects(ws.list(cancel.signal), failure("CANCELLED"));
  await assert.rejects(ws.read(source, cancel.signal), failure("CANCELLED"));
});

test("deny generated scaffolds, metadata and mixed blueprint directories", async t => {
  const { root, write } = fixture(t);
  for (const name of ["trust.json", "generation-manifest.json", ".qbg-manifest.json", "import-manifest.json",
    "src/contracts/types.h", "out/src/modules/foo/contract.h", "src/main.cpp", "src/external/a.cpp",
    "src/runtime/workflow_controller.cpp", "src/runtime/workflow_controller.h",
    "src/modules/x/implementation/placeholder.h", "CMakeLists.txt", "tests/scaffold_smoke.cpp"])
    assert.throws(() => assertEditablePath(name), failure("PATH_UNSAFE"), name);
  const name = "blueprint/blueprint.json";
  const target = write(name, "{}");
  const ws = await Workspace.open(root);
  const snapshot = await ws.read(name);
  await assert.rejects(ws.applyApproved(snapshot, "{ }", true), failure("PATH_UNSAFE"));
  const extra = write("blueprint/unrelated.txt", "preserve");
  await assert.rejects(ws.applyApproved(snapshot, "{ }", true, undefined, "blueprint"), failure("PATH_UNSAFE"));
  assert.equal(fs.readFileSync(target, "utf8"), "{}");
  fs.unlinkSync(extra);
  const written = await ws.applyApproved(snapshot, "{ }", true, undefined, "blueprint");
  assert.equal(written.text, "{ }");
  write("src/contracts/blueprint.json", "{}");
  write("src/contracts/source-blueprint.json", "{}");
  await assert.rejects(ws.assertEditable(written, undefined, "blueprint"), failure("PATH_UNSAFE"));
});

test("enumeration reports an over-limit tree rather than a partial inventory", async t => {
  const { root, file } = fixture(t);
  for (let i = 0; i <= MAX_FILES; ++i) fs.writeFileSync(file(i + ".txt"), "");
  const ws = await Workspace.open(root);
  await assert.rejects(ws.inventory(), failure("WORKSPACE_LIMIT"));
});

test("a user edit after staging but before publication remains intact", async t => {
  const { root, write } = fixture(t);
  const file = write(source, initial);
  const ws = await Workspace.open(root);
  const before = await ws.read(source);
  const sync = fs.fsyncSync;
  const handwritten = initial + "// newer revision";
  t.mock.method(fs, "fsyncSync", (fd: number) => { sync(fd); fs.writeFileSync(file, handwritten); });
  await assert.rejects(ws.applyApproved(before, revised, true), failure("STALE_FILE"));
  assert.equal(fs.readFileSync(file, "utf8"), handwritten);
  assert.deepEqual(fs.readdirSync(path.dirname(file)), ["logic.cpp"]);
});

test("Qt and qbg manifests can protect additional files but cannot authorize a write", async t => {
  const { root, write } = fixture(t);
  const qtName = "work/generated-project/src/generated.cpp";
  const qtFile = write(qtName, initial);
  const sha = "a".repeat(64);
  write("work/generation-manifest.json", JSON.stringify({ version: 2, modules: [], blueprintSha256: sha,
    files: {}, batches: {}, protectedFiles: { "src/GENERATED.cpp": sha } }));
  const qbgFile = write(source, initial);
  write(".qbg-manifest.json", JSON.stringify({ generated: { [source]: "protected" } }));
  const ws = await Workspace.open(root);
  const qt = await ws.read(qtName);
  const qbg = await ws.read(source);
  await assert.rejects(ws.assertEditable(qt), failure("PATH_UNSAFE"));
  await assert.rejects(ws.assertEditable(qbg), failure("PATH_UNSAFE"));
  await assert.rejects(ws.applyApproved(qt, revised, true), failure("PATH_UNSAFE"));
  await assert.rejects(ws.applyApproved(qbg, revised, true), failure("PATH_UNSAFE"));
  assert.equal(fs.readFileSync(qtFile, "utf8"), initial);
  assert.equal(fs.readFileSync(qbgFile, "utf8"), initial);
  write(".qbg-manifest.json", "{");
  await assert.rejects(ws.applyApproved(qbg, revised, true), failure("PATH_UNSAFE"));
  write(".qbg-manifest.json", JSON.stringify({ generated: { "../outside.cpp": "ignored" } }));
  await ws.assertEditable(qbg);
  assert.equal((await ws.applyApproved(qbg, revised, true)).text, revised);
  await assert.rejects(ws.assertEditable(qbg), failure("STALE_FILE"));
});

test("a generated tree appearing during blueprint staging prevents publication", async t => {
  const { root, write } = fixture(t);
  const name = "blueprint/blueprint.json";
  const file = write(name, "{}");
  const ws = await Workspace.open(root);
  const snapshot = await ws.read(name);
  await ws.assertEditable(snapshot, undefined, "blueprint");
  const sync = fs.fsyncSync;
  t.mock.method(fs, "fsyncSync", (fd: number) => {
    sync(fd);
    write("src/contracts/source-blueprint.json", "{}");
    write("src/contracts/blueprint.json", "{}");
  });
  await assert.rejects(ws.applyApproved(snapshot, "{ }", true, undefined, "blueprint"), failure("PATH_UNSAFE"));
  assert.deepEqual(fs.readdirSync(path.dirname(file)), ["blueprint.json"]);
  assert.equal(fs.readFileSync(file, "utf8"), "{}");
});

test("a missing or incomplete Qt manifest does not authorize the generated tree", async t => {
  const { root, write } = fixture(t);
  const name = "work/generated-project/src/custom.cpp";
  const target = write(name, initial);
  const ws = await Workspace.open(root);
  const before = await ws.read(name);
  await assert.rejects(ws.assertEditable(before), failure("PATH_UNSAFE"));
  const hash = "c".repeat(64);
  const valid = {
    version: 2, blueprintSha256: hash, modules: ["logic"],
    protectedFiles: { "src/main.cpp": hash }, files: {}, batches: {},
  };
  const marker = write("work/generation-manifest.json", JSON.stringify(valid));
  await ws.assertEditable(before);
  fs.unlinkSync(marker);
  await assert.rejects(ws.applyApproved(before, revised, true), failure("PATH_UNSAFE"));
  for (const malformed of [{ protectedFiles: {} }, { ...valid, protectedFiles: {} },
    { ...valid, modules: ["logic", "LOGIC"] }, { ...valid, protectedFiles: { "../outside": hash } },
    { ...valid, files: { [source]: { sha256: hash, nodeId: "logic", generationId: "missing" } } }]) {
    fs.writeFileSync(marker, JSON.stringify(malformed));
    await assert.rejects(ws.applyApproved(before, revised, true), failure("PATH_UNSAFE"));
    assert.equal(fs.readFileSync(target, "utf8"), initial);
  }
  fs.writeFileSync(marker, JSON.stringify(valid));
  assert.equal((await ws.applyApproved(before, revised, true)).text, revised);
});

test("Qt accepted files require a matching candidate and non-colliding owned paths", () => {
  const hash = "a".repeat(64);
  const candidate = { sha256: hash, baselineSha256: "", state: "accepted" };
  const accepted = { nodeId: "logic", sha256: hash, generationId: "g1" };
  const batch = { nodeId: "logic", model: "local", summary: "", promptSha256: hash, state: "active",
    files: { [source]: candidate } };
  const manifest = { version: 1, blueprintSha256: hash, modules: ["logic"],
    protectedFiles: { "src/main.cpp": hash }, files: { [source]: accepted }, batches: { g1: batch } };
  assert.equal(isQtManifest(manifest), true);
  assert.equal(isQtManifest({ ...manifest, version: 2 }), true);
  assert.equal(isQtManifest({ ...manifest, version: 3 }), false);
  assert.equal(isQtManifest({ ...manifest, batches: { g1: batch, G1: batch } }), false);
  assert.equal(isQtManifest({ ...manifest, protectedFiles: { [source]: hash } }), false);
  for (const files of [{ [source]: { ...candidate, state: "pending" } },
    { [source]: { ...candidate, baselineSha256: "modified" } },
    { [source]: candidate, [source + "/nested.cpp"]: candidate },
    { [source]: candidate, "tests/other/logic.cpp": candidate }])
    assert.equal(isQtManifest({ ...manifest, batches: { g1: { ...batch, files } } }), false);
});

test("narrowing a workspace to a subfolder cannot hide scaffold or workspace ownership", async t => {
  const { file, write } = fixture(t);
  for (const [folder, name] of [
    ["src/modules/logic", "contract.h"], ["src/runtime", "workflow_controller.cpp"],
    ["src", "main.cpp"], ["src/contracts", "types.h"], ["tests", "scaffold_smoke.cpp"],
    ["work/generated-project", "src/custom.cpp"], ["work/generated-project/src", "custom.cpp"],
  ]) {
    write(folder + "/" + name, initial);
    const ws = await Workspace.open(file(folder));
    const before = await ws.read(name);
    await assert.rejects(ws.assertEditable(before), failure("PATH_UNSAFE"));
    await assert.rejects(ws.applyApproved(before, revised, true), failure("PATH_UNSAFE"));
  }
});
