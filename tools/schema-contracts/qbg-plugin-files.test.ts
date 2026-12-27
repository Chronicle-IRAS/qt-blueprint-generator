import childProcess from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { afterEach, expect, it, vi } from "vitest";
import { pluginDirectory, publishPluginFiles } from "./qbg-plugin-files.js";

vi.setConfig({ testTimeout: 60_000 });
const roots: string[] = [];
const files = { "plugin.json": "{}\n", "README.md": "# 示例\n", "tests.json": '{"cases":[]}\n' };
const archive = "qbg-org.example.demo-1.0.0.tar.gz";
const bytes = Uint8Array.of(0x1f, 0x8b, 0, 255);
const pack = { [archive]: bytes };

function setup() {
  const root = fs.realpathSync.native(fs.mkdtempSync(path.join(os.tmpdir(), "qbg-plugin-")));
  roots.push(root);
  const dir = path.join(root, "中文 插件");
  return { root, dir, file: (name: string) => path.join(dir, name) };
}

afterEach(() => {
  vi.restoreAllMocks();
  for (const root of roots.splice(0)) fs.rmSync(root, { recursive: true, force: true });
});

it.each([false, true])("previews and publishes only complete scaffolds (existing directory %s)", async exists => {
  const { dir, file } = setup();
  if (exists) fs.mkdirSync(dir);
  await publishPluginFiles(dir, files, true);
  expect(fs.existsSync(dir)).toBe(exists);
  if (exists) expect(fs.readdirSync(dir)).toEqual([]);
  await publishPluginFiles(dir, files, false);
  expect(await pluginDirectory(dir)).toBe(dir);
  expect(fs.readdirSync(dir).sort()).toEqual(Object.keys(files).sort());
  for (const [name, data] of Object.entries(files)) {
    expect(fs.readFileSync(file(name))).toEqual(Buffer.from(data));
    expect(fs.statSync(file(name)).nlink).toBe(1);
  }
  for (const dry of [true, false])
    await expect(publishPluginFiles(dir, files, dry)).rejects.toMatchObject({ exitCode: 6 });
});

it("packs into a nonempty output folder without claiming old archives or unrelated files", async () => {
  const { dir, file } = setup();
  fs.mkdirSync(dir);
  fs.writeFileSync(file("notes.txt"), "user file");
  await expect(publishPluginFiles(dir, files, false)).rejects.toMatchObject({ exitCode: 6 });
  await publishPluginFiles(dir, pack, true, "pack");
  expect(fs.readdirSync(dir)).toEqual(["notes.txt"]);
  await publishPluginFiles(dir, pack, false, "pack");
  for (const dry of [true, false]) {
    await expect(publishPluginFiles(dir, { [archive]: "overwrite" }, dry, "pack"))
      .rejects.toMatchObject({ exitCode: 6 });
  }
  expect(fs.readFileSync(file(archive))).toEqual(Buffer.from(bytes));
  expect(fs.readFileSync(file("notes.txt"), "utf8")).toBe("user file");
  expect(fs.readdirSync(dir).sort()).toEqual(["notes.txt", archive]);
});

it("requires an existing parent and rejects traversal before path resolution", async () => {
  const { root, dir } = setup();
  const absent = path.join(dir, "missing");
  await expect(publishPluginFiles(absent, files, false)).rejects.toMatchObject({ exitCode: 3 });
  await expect(pluginDirectory(absent)).rejects.toMatchObject({ exitCode: 3 });
  for (const unsafe of [dir + "/../escape", dir + "\\..\\escape", path.join(root, ".git", "subdir"),
    path.join(root, ".qbg-stage"), path.join(root, "nul")]) {
    await expect(publishPluginFiles(unsafe, files, false)).rejects.toMatchObject({ exitCode: 6 });
    await expect(pluginDirectory(unsafe)).rejects.toMatchObject({ exitCode: 6 });
  }
  for (const name of ["../x.tar.gz", "sub/x.tar.gz", "sub\\x.tar.gz", "CON.tar.gz", "plugin.json", "name.tar.gz\n"]) {
    await expect(publishPluginFiles(dir, { [name]: bytes }, false, "pack")).rejects.toMatchObject({ exitCode: 6 });
  }
  await expect(publishPluginFiles(dir, { ...files, "extra.js": "bad" }, false)).rejects.toMatchObject({ exitCode: 6 });
  expect(fs.readdirSync(root)).toEqual([]);
});

it("does not follow a junction or replace an archive linked to another file", async () => {
  const { root, dir, file } = setup();
  const alias = path.join(root, "alias");
  fs.mkdirSync(dir);
  fs.symlinkSync(dir, alias, process.platform === "win32" ? "junction" : "dir");
  await expect(pluginDirectory(alias)).rejects.toMatchObject({ exitCode: 6 });
  await expect(publishPluginFiles(alias, files, false)).rejects.toMatchObject({ exitCode: 6 });
  await expect(publishPluginFiles(path.join(alias, "dist"), pack, true, "pack")).rejects.toMatchObject({ exitCode: 6 });
  expect(fs.readdirSync(dir)).toEqual([]);
  const original = path.join(root, "keep");
  fs.writeFileSync(original, "unrelated");
  fs.linkSync(original, file(archive));
  await expect(publishPluginFiles(dir, pack, false, "pack")).rejects.toMatchObject({ exitCode: 6 });
  expect(fs.readFileSync(original, "utf8")).toBe("unrelated");
  expect(fs.statSync(original).nlink).toBe(2);
});

it("refuses stale transactions and preserves a writer that wins the archive name", async () => {
  const { dir, file } = setup();
  fs.mkdirSync(file(".qbg-stage"), { recursive: true });
  await expect(publishPluginFiles(dir, pack, false, "pack")).rejects.toMatchObject({ exitCode: 6 });
  fs.rmdirSync(file(".qbg-stage"));
  const link = fs.linkSync;
  vi.spyOn(fs, "linkSync").mockImplementationOnce((from, to) => {
    fs.writeFileSync(to, "winner", { flag: "wx" });
    link(from, to);
  });
  await expect(publishPluginFiles(dir, pack, false, "pack")).rejects.toMatchObject({ exitCode: 6 });
  expect(fs.readdirSync(dir)).toEqual([archive]);
  expect(fs.readFileSync(file(archive), "utf8")).toBe("winner");
});

it("points create to an interrupted transaction before reporting a nonempty directory", async () => {
  const { dir, file } = setup();
  fs.mkdirSync(file(".qbg-stage"), { recursive: true });
  fs.writeFileSync(file(".qbg-stage/plugin.json"), "recover");
  fs.writeFileSync(file("README.md"), "existing");
  for (const dryRun of [true, false]) {
    await expect(publishPluginFiles(dir, files, dryRun)).rejects.toMatchObject({
      exitCode: 6, message: expect.stringMatching(/interrupted transaction.*\.qbg-stage/),
    });
  }
  expect(fs.readFileSync(file(".qbg-stage/plugin.json"), "utf8")).toBe("recover");
  expect(fs.readFileSync(file("README.md"), "utf8")).toBe("existing");
});

it.each(["ENOTSUP", "EOPNOTSUPP"])("explains a missing hard-link capability on %s and rolls back", async code => {
  const { dir, file } = setup();
  const link = fs.linkSync;
  vi.spyOn(fs, "linkSync").mockImplementation((from, to) => {
    if (to === file("plugin.json")) throw Object.assign(new Error("unsupported"), { code });
    link(from, to);
  });
  await expect(publishPluginFiles(dir, files, false)).rejects.toMatchObject({
    exitCode: 3, message: expect.stringMatching(/local volume.*hard links/),
  });
  expect(fs.existsSync(dir)).toBe(false);
});

it("rolls back a failed staging write without deleting an existing directory", async () => {
  const { dir } = setup();
  fs.mkdirSync(dir);
  vi.spyOn(fs, "fsyncSync").mockImplementationOnce(() => { throw new Error("Disk full"); });
  await expect(publishPluginFiles(dir, files, false)).rejects.toMatchObject({ exitCode: 3 });
  expect(fs.readdirSync(dir)).toEqual([]);
});

it("publishes the descriptor last and rolls back earlier publications on interruption", async () => {
  const { dir, file } = setup();
  const link = fs.linkSync;
  const published: string[] = [];
  vi.spyOn(fs, "linkSync").mockImplementation((from, to) => {
    if (to === file("plugin.json")) throw new Error("Interrupted");
    link(from, to);
    published.push(path.basename(String(to)));
  });
  await expect(publishPluginFiles(dir, files, false)).rejects.toMatchObject({ exitCode: 3 });
  expect(published.sort()).toEqual(["README.md", "tests.json"]);
  expect(fs.existsSync(dir)).toBe(false);
});

it("leaves a concurrent edit intact when rollback cannot prove ownership", async () => {
  const { dir, file } = setup();
  const link = fs.linkSync;
  vi.spyOn(fs, "linkSync").mockImplementation((from, to) => {
    if (to === file("plugin.json")) {
      fs.writeFileSync(file("README.md"), "user edit during create");
      throw new Error("Interrupted");
    }
    link(from, to);
  });
  await expect(publishPluginFiles(dir, files, false)).rejects.toMatchObject({
    exitCode: 6, code: "OUTPUT_RECOVERY_REQUIRED", data: { committed: false, stage: file(".qbg-stage") },
  });
  expect(fs.readFileSync(file("README.md"), "utf8")).toBe("user edit during create");
  expect(fs.existsSync(file("plugin.json"))).toBe(false);
});

it("rejects a short staging write before publishing the archive", async () => {
  const { dir } = setup();
  const write = fs.writeFileSync;
  vi.spyOn(fs, "writeFileSync").mockImplementationOnce((fd) => write(fd, bytes.subarray(0, 1)));
  await expect(publishPluginFiles(dir, pack, false, "pack")).rejects.toMatchObject({ exitCode: 3 });
  expect(fs.existsSync(dir)).toBe(false);
});

it("never continues publishing or cleaning through a replaced output directory", async () => {
  const { root, dir } = setup();
  const saved = path.join(root, "original");
  const outside = path.join(root, "elsewhere");
  fs.mkdirSync(outside);
  fs.writeFileSync(path.join(outside, "README.md"), "untouched");
  const link = fs.linkSync;
  vi.spyOn(fs, "linkSync").mockImplementationOnce((from, to) => {
    link(from, to);
    fs.renameSync(dir, saved);
    fs.symlinkSync(outside, dir, process.platform === "win32" ? "junction" : "dir");
  });
  await expect(publishPluginFiles(dir, files, false)).rejects.toMatchObject({
    exitCode: 6, code: "OUTPUT_RECOVERY_REQUIRED",
  });
  expect(fs.readdirSync(outside)).toEqual(["README.md"]);
  expect(fs.readFileSync(path.join(outside, "README.md"), "utf8")).toBe("untouched");
  expect(fs.existsSync(path.join(saved, "plugin.json"))).toBe(false);
});

it("abandons a scaffold if an unrelated file arrives during publication", async () => {
  const { dir, file } = setup();
  const link = fs.linkSync;
  vi.spyOn(fs, "linkSync").mockImplementationOnce((from, to) => {
    link(from, to);
    fs.writeFileSync(file("note.txt"), "unrelated");
  });
  await expect(publishPluginFiles(dir, files, false)).rejects.toMatchObject({ exitCode: 6 });
  expect(fs.readdirSync(dir)).toEqual(["note.txt"]);
  expect(fs.readFileSync(file("note.txt"), "utf8")).toBe("unrelated");
});

it.runIf(process.platform === "win32")("rejects native reparse attributes and unavailable checks before writing", async () => {
  const { root, dir } = setup();
  const probe = vi.spyOn(childProcess, "execFile").mockImplementation(((...args: any[]) => ({
    stdin: { on() { return this; }, end(data: string) {
      args.at(-1)(null, JSON.stringify(JSON.parse(data).map(() => 0x400)), "");
    } },
  })) as any);
  await expect(pluginDirectory(root)).rejects.toMatchObject({ code: "PATH_UNSAFE", exitCode: 6 });
  await expect(publishPluginFiles(dir, files, false)).rejects.toMatchObject({ code: "PATH_UNSAFE", exitCode: 6 });
  probe.mockImplementationOnce(((...args: any[]) => {
    queueMicrotask(() => args.at(-1)(new Error("PowerShell unavailable"), "", ""));
    return { stdin: { on() { return this; }, end() {} } };
  }) as any);
  await expect(publishPluginFiles(dir, pack, false, "pack")).rejects.toMatchObject({ code: "PATH_UNSAFE", exitCode: 6 });
  expect(fs.readdirSync(root)).toEqual([]);
});
