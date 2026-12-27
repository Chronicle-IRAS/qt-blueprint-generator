import childProcess from "node:child_process";
import { createHash } from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { afterEach, expect, it, vi } from "vitest";
import { writeOutput } from "./qbg-compile-output.js";
import type { Source } from "./qbg-core.js";

vi.setConfig({ testTimeout: 60_000 });

const roots: string[] = [];
const main = { path: "src/main.cpp", content: "// generated\n", protected: false };
const user = { path: "src/modules/page/implementation/page.cpp", content: "// starter\n", protected: true };
const header = { path: "src/modules/page/contract.h", content: "// contract\n", protected: false };
const files = [main, user, header];
const manifest = ".qbg-manifest.json";

function setup() {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "qbg-output-"));
  roots.push(root);
  const output = path.join(root, "中文 output");
  const file = path.join(root, "blueprint", "blueprint.json");
  fs.mkdirSync(path.dirname(file));
  const sourceText = '{"projectId":"demo"}';
  fs.writeFileSync(file, sourceText);
  const source: Source = { file, sourceText, sha256: createHash("sha256").update(sourceText).digest("hex") };
  const target = (name: string) => path.join(output, name);
  const read = (name: string) => fs.readFileSync(target(name), "utf8");
  return { root, source, output, target, read };
}

afterEach(() => {
  vi.restoreAllMocks();
  for (const root of roots.splice(0)) fs.rmSync(root, { recursive: true, force: true });
});

it("plans the same files without writing and preserves hand edits and unrelated files on regeneration", async () => {
  const { source, output, target, read } = setup();
  const preview = await writeOutput(source, output, files, true);
  expect(fs.existsSync(output)).toBe(false);
  const created = await writeOutput(source, output, files, false);
  expect(preview.data).toEqual({ ...(created.data as object), dryRun: true });
  expect(read(user.path)).toBe(user.content);
  fs.writeFileSync(target(user.path), "// 手写代码\r\n");
  fs.writeFileSync(target("notes.txt"), "unrelated");
  const snapshot = read(manifest);
  const next = [{ ...main, content: "v2" }, { ...user, content: "new starter" }, header];
  expect((await writeOutput(source, output, next, true)).data).toMatchObject({ files: [
    { path: main.path, action: "update" }, { path: user.path, action: "preserve", protected: true },
    { path: header.path, action: "unchanged" }, { path: manifest, action: "update" },
  ] });
  expect(read(main.path)).toBe(main.content);
  expect(read(manifest)).toBe(snapshot);
  await writeOutput(source, output, next, false);
  expect(read(main.path)).toBe("v2");
  expect(read(user.path)).toBe("// 手写代码\r\n");
  expect(read("notes.txt")).toBe("unrelated");
  await writeOutput(source, output, [main], false);
  expect(read(header.path)).toBe(header.content);
  expect(read(user.path)).toBe("// 手写代码\r\n");
  await writeOutput(source, output, files, false);
  expect(read(user.path)).toBe("// 手写代码\r\n");
});

it.each([true, false])("reports conflicts before touching the output (dry run %s)", async dry => {
  const { source, output, target, read } = setup();
  await writeOutput(source, output, files, false);
  fs.writeFileSync(target(header.path), "edited by hand");
  const next = [{ ...main, content: "would change" }, user, header];
  await expect(writeOutput(source, output, next, dry)).rejects.toMatchObject({
    exitCode: 6, data: { files: expect.arrayContaining([expect.objectContaining({ path: header.path, action: "conflict" })]) },
  });
  expect(read(main.path)).toBe(main.content);
  expect(read(header.path)).toBe("edited by hand");
});

it("does not claim existing files, trust corrupt baselines or write using a stale blueprint", async () => {
  const { source, output, target, read } = setup();
  fs.mkdirSync(target("src"), { recursive: true });
  fs.writeFileSync(target(main.path), "mine");
  await expect(writeOutput(source, output, files, false)).rejects.toMatchObject({ exitCode: 6 });
  expect(read(main.path)).toBe("mine");
  expect(fs.existsSync(target(manifest))).toBe(false);
  fs.writeFileSync(target(manifest), "not a baseline");
  await expect(writeOutput(source, output, [header], false)).rejects.toMatchObject({ exitCode: 6 });
  expect(read(manifest)).toBe("not a baseline");
  fs.writeFileSync(source.file, "{}");
  await expect(writeOutput(source, path.join(output, "other"), files, false)).rejects.toMatchObject({ exitCode: 6 });
  expect(fs.existsSync(target("other"))).toBe(false);
});

it("rejects aliases, traversal, nested blueprints, hard links and directory junctions", async () => {
  const { source, output, target, root } = setup();
  for (const name of ["../lost", "src/../lost", "src\\bad", "src/con.cpp", "src/MAIN.cpp", "src", ".git/config"]) {
    await expect(writeOutput(source, output, [main, { ...user, path: name }], false)).rejects.toMatchObject({ exitCode: 6 });
  }
  expect(fs.existsSync(output)).toBe(false);
  await expect(writeOutput(source, path.join(root, "blueprint", "out"), files, false)).rejects.toMatchObject({ exitCode: 6 });
  await expect(writeOutput(source, root, files, false)).rejects.toMatchObject({ exitCode: 6 });
  const outside = path.join(root, "outside");
  fs.mkdirSync(outside);
  fs.mkdirSync(output);
  fs.symlinkSync(outside, target("src"), process.platform === "win32" ? "junction" : "dir");
  await expect(writeOutput(source, output, files, false)).rejects.toMatchObject({ exitCode: 6 });
  expect(fs.readdirSync(outside)).toEqual([]);
  fs.unlinkSync(target("src"));
  fs.mkdirSync(target("src"));
  const other = path.join(outside, "file");
  fs.writeFileSync(other, "unrelated");
  fs.linkSync(other, target(main.path));
  await expect(writeOutput(source, output, files, false)).rejects.toMatchObject({ exitCode: 6 });
  expect(fs.readFileSync(other, "utf8")).toBe("unrelated");
  expect(fs.readFileSync(source.file, "utf8")).toBe(source.sourceText);
});

it.runIf(process.platform === "win32")("fails closed when native Windows reparse attributes mark output paths", async () => {
  const { source, output } = setup();
  vi.spyOn(childProcess, "execFile").mockImplementation(((...args: any[]) => ({
    stdin: { on() { return this; }, end(data: string) {
      args.at(-1)(null, JSON.stringify(JSON.parse(data).map(() => 0x400)), "");
    } },
  })) as any);
  for (const dryRun of [true, false])
    await expect(writeOutput(source, output, files, dryRun)).rejects.toMatchObject({ exitCode: 6, code: "PATH_UNSAFE" });
  expect(fs.existsSync(output)).toBe(false);
});

it.runIf(process.platform === "win32")("fails closed when Windows attribute inspection is unavailable", async () => {
  const { source, output } = setup();
  vi.spyOn(childProcess, "execFile").mockImplementationOnce(((...args: any[]) => {
    queueMicrotask(() => args.at(-1)(new Error("PowerShell unavailable"), "", ""));
    return { stdin: { on() { return this; }, end() {} } } as any;
  }) as any);
  await expect(writeOutput(source, output, files, false)).rejects.toMatchObject({ exitCode: 6, code: "PATH_UNSAFE" });
  expect(fs.existsSync(output)).toBe(false);
});

it("rolls back earlier updates and creations if the final publication fails", async () => {
  const { source, output, read, target } = setup();
  await writeOutput(source, output, [main], false);
  const baseline = read(manifest);
  const link = fs.linkSync;
  const fail = vi.spyOn(fs, "linkSync").mockImplementation((from, to) => {
    if (to === target(manifest)) {
      fail.mockRestore();
      throw new Error("simulated publication failure");
    }
    return link(from, to);
  });
  await expect(writeOutput(source, output, [{ ...main, content: "v2" }, user, header], false)).rejects.toMatchObject({ exitCode: 3 });
  expect(read(main.path)).toBe(main.content);
  expect(read(manifest)).toBe(baseline);
  expect(fs.readdirSync(target("src"))).toEqual(["main.cpp"]);
  expect(fs.readdirSync(output).sort()).toEqual([manifest, "src"]);
});

it("does not overwrite an external edit made after staging", async () => {
  const { source, output, read, target } = setup();
  await writeOutput(source, output, files, false);
  const link = fs.linkSync;
  const mutate = vi.spyOn(fs, "linkSync").mockImplementation((from, to) => {
    if (to === target(main.path)) {
      mutate.mockRestore();
      fs.writeFileSync(target(header.path), "concurrent edit");
    }
    return link(from, to);
  });
  await expect(writeOutput(source, output, [{ ...main, content: "v2" }, { ...header, content: "v2" }], false))
    .rejects.toMatchObject({ exitCode: 6 });
  expect(read(main.path)).toBe(main.content);
  expect(read(header.path)).toBe("concurrent edit");
});

it("never uses an interrupted staging directory or writes below a nested project marker", async () => {
  const { source, output, target, read } = setup();
  fs.mkdirSync(target("src/modules/page"), { recursive: true });
  fs.writeFileSync(target("src/modules/page/blueprint.json"), "mine");
  await expect(writeOutput(source, output, files, false)).rejects.toMatchObject({ exitCode: 6 });
  expect(read("src/modules/page/blueprint.json")).toBe("mine");
  expect(fs.readdirSync(target("src"))).toEqual(["modules"]);
  fs.mkdirSync(target(".qbg-stage"));
  fs.writeFileSync(target(".qbg-stage/0.old"), "original");
  await expect(writeOutput(source, output, [main], false)).rejects.toMatchObject({ exitCode: 6 });
  expect(read(".qbg-stage/0.old")).toBe("original");
  expect(fs.existsSync(target(main.path))).toBe(false);
});

it.each(["blueprint", "project", "src/blueprint", "src/project", "src/modules/page/project"])(
  "protects an existing %s/blueprint.json in the output tree", async subdir => {
    const { source, output, target, read } = setup();
    const existing = subdir + "/blueprint.json";
    fs.mkdirSync(target(subdir), { recursive: true });
    fs.writeFileSync(target(existing), "other project");
    for (const dryRun of [true, false]) {
      await expect(writeOutput(source, output, files, dryRun)).rejects.toMatchObject({ exitCode: 6 });
      expect(read(existing)).toBe("other project");
      for (const name of [manifest, ".qbg-stage", ...files.map(file => file.path)])
        expect(fs.existsSync(target(name))).toBe(false);
    }
  });

it("never generates inside a staging path, even if it has no recovery files yet", async () => {
  const { source, output, target, read } = setup();
  fs.mkdirSync(target(".qbg-stage"), { recursive: true });
  fs.writeFileSync(target(".qbg-stage/0.old"), "recover me");
  for (const dir of [".qbg-stage", ".qbg-stage/output", "nested/.QBG-STAGE/generated"])
    for (const dryRun of [true, false])
      await expect(writeOutput(source, target(dir), files, dryRun)).rejects.toMatchObject({ exitCode: 6 });
  expect(read(".qbg-stage/0.old")).toBe("recover me");
  expect(fs.readdirSync(target(".qbg-stage"))).toEqual(["0.old"]);
  expect(fs.readdirSync(output)).toEqual([".qbg-stage"]);
});

it("allows the default generated directory alongside the project's blueprint folder", async () => {
  const { source, root } = setup();
  const output = path.join(root, "generated");
  await writeOutput(source, output, files, true);
  expect(fs.existsSync(output)).toBe(false);
  await writeOutput(source, output, files, false);
  expect(fs.readFileSync(path.join(output, main.path), "utf8")).toBe(main.content);
  expect(fs.readFileSync(source.file, "utf8")).toBe(source.sourceText);
  expect(fs.existsSync(path.join(output, ".qbg-stage"))).toBe(false);
});

it("cleans only its own new directories when staging cannot finish", async () => {
  const { source, output, root } = setup();
  vi.spyOn(fs, "fsyncSync").mockImplementationOnce(() => { throw new Error("disk full"); });
  await expect(writeOutput(source, path.join(output, "nested"), files, false)).rejects.toMatchObject({ exitCode: 3 });
  expect(fs.readdirSync(root)).toEqual(["blueprint"]);
});

it("detects a concurrent edit to an otherwise unchanged file before committing", async () => {
  const { source, output, read, target } = setup();
  await writeOutput(source, output, files, false);
  const link = fs.linkSync;
  const mutate = vi.spyOn(fs, "linkSync").mockImplementation((from, to) => {
    mutate.mockRestore();
    link(from, to);
    fs.writeFileSync(target(header.path), "new content");
  });
  await expect(writeOutput(source, output, [{ ...main, content: "v2" }, user, header], false))
    .rejects.toMatchObject({ exitCode: 6 });
  expect(read(main.path)).toBe(main.content);
  expect(read(header.path)).toBe("new content");
  expect(fs.existsSync(target(".qbg-stage"))).toBe(false);
});

it("keeps recoverable originals if a user edits a newly published file during rollback", async () => {
  const { source, output, read, target } = setup();
  await writeOutput(source, output, [main], false);
  const link = fs.linkSync;
  const mutate = vi.spyOn(fs, "linkSync").mockImplementation((from, to) => {
    mutate.mockRestore();
    link(from, to);
    fs.writeFileSync(target(main.path), "external edit");
  });
  await expect(writeOutput(source, output, [{ ...main, content: "v2" }], false))
    .rejects.toMatchObject({ exitCode: 6, code: "OUTPUT_RECOVERY_REQUIRED",
      data: { committed: false, recovery: [{ path: main.path, backup: "0.old" }] } });
  expect(read(main.path)).toBe("external edit");
  expect(read(".qbg-stage/0.old")).toBe(main.content);
});
