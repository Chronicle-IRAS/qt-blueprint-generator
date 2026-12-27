import childProcess from "node:child_process";
import fs from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { afterEach, expect, it, vi } from "vitest";
import * as project from "./blueprint-project.js";
import { context, sourceFile } from "./qbg-core.js";
import { init, suggest } from "./qbg-project.js";
import { runQbg } from "./qbg-test-utils.js";

vi.setConfig({ testTimeout: 90_000 });

const roots: string[] = [];
async function temporary() {
  const root = await fs.realpath(await fs.mkdtemp(path.join(tmpdir(), "qbg-project-")));
  roots.push(root);
  return root;
}
afterEach(async () => {
  vi.restoreAllMocks();
  for (const root of roots.splice(0)) await fs.rm(root, { recursive: true, force: true });
});

it("previews a typed workflow, applies its ops on stdin and proposes a single follow-up change", async () => {
  const dir = path.join(await temporary(), "观测 工程");
  const file = path.join(dir, "blueprint", "blueprint.json");
  const trust = path.join(dir, "trust.json");
  const created = await runQbg(["init", dir, "--name", "Observatory"]);
  expect(created.status, created.stdout).toBe(0);
  expect(created.json.data).toMatchObject({ directory: dir, file, trust, projectName: "Observatory", writeState: "verified" });
  expect(await fs.readdir(path.dirname(file))).toEqual(["blueprint.json"]);
  const original = await fs.readFile(file, "utf8");
  const bundle = JSON.parse(await fs.readFile(trust, "utf8"));
  expect(bundle.trustedLocks.length).toBeGreaterThan(0);
  expect(JSON.parse(original)).toMatchObject({
    projectId: created.json.data.projectId, projectName: "Observatory", pluginLocks: bundle.trustedLocks,
    units: [{ id: "main", targetId: "org.blueprint.qt/widgets" }], nodes: [], edges: [],
  });

  const draft = await runQbg(["suggest", file, "--prompt", "读入观测站列表，去重，按海拔排序，显示结果"]);
  expect(draft.status, draft.stdout).toBe(0);
  const { ops, sha256, changes } = draft.json.data;
  expect(draft.json.data).toMatchObject({ mode: "draft", sha256: created.json.data.sha256, writeState: "not-written" });
  expect(changes).toHaveLength(ops.length);
  expect(ops.filter((op: { kind: string }) => op.kind === "add-node")).toHaveLength(6);
  expect(ops.filter((op: { kind: string }) => op.kind === "add-edge")).toHaveLength(11);
  expect(await fs.readFile(file, "utf8")).toBe(original);

  const applied = await runQbg(["apply", file, "--ops", "-", "--expect-sha256", sha256], JSON.stringify(ops));
  expect(applied.status, applied.stdout).toBe(0);
  const saved = await fs.readFile(file, "utf8");
  expect(JSON.parse(saved).nodes).toHaveLength(6);
  const change = await runQbg(["suggest", file, "--trust", trust, "--prompt", "把排序改成按名称降序"]);
  expect(change.status, change.stdout).toBe(0);
  expect(change.json.data).toMatchObject({ mode: "modify", ops: [{ kind: "node-property" }] });
  expect(await fs.readFile(file, "utf8")).toBe(saved);

  const plan = await runQbg(["compile", file, "--dry-run"]);
  expect(plan.status, plan.stdout).toBe(0);
  expect(plan.json.data).toMatchObject({ steps: 4, hasUiPage: true, dryRun: true });
  expect(plan.json.data.files.filter((entry: { protected: boolean }) => entry.protected)).toHaveLength(4);
  expect((await fs.readdir(dir)).sort()).toEqual(["blueprint", "trust.json"]);
});

it("accepts an empty directory, reports ambiguous requests and preserves the original on retries", async () => {
  const dir = await temporary();
  const ctx = await context(undefined);
  await init(ctx, dir, {});
  const file = path.join(dir, "blueprint", "blueprint.json");
  const source = await sourceFile(file);
  await expect(suggest(ctx, source, "读取 CSV 或 Excel 文件，显示结果"))
    .rejects.toMatchObject({ exitCode: 2, code: "AMBIGUOUS_REQUEST", message: expect.stringContaining("--prompt") });
  await expect(suggest(ctx, source, "x", "invalid")).rejects.toMatchObject({ exitCode: 2 });
  await expect(init(ctx, dir, { name: "Other" })).rejects.toMatchObject({ exitCode: 6 });
  await expect(init(ctx, path.join(dir, "nested"), {})).rejects.toMatchObject({ exitCode: 6 });
  expect(await fs.readFile(file, "utf8")).toBe(source.sourceText);
  expect((await fs.readdir(dir)).sort()).toEqual(["blueprint", "trust.json"]);
});

it("does not create files for an unavailable target or follow an output link", async () => {
  const dir = await temporary();
  const ctx = await context(undefined);
  await expect(init(ctx, path.join(dir, "missing"), { target: "unknown/target" }))
    .rejects.toMatchObject({ exitCode: 2, code: "TARGET_UNAVAILABLE" });
  expect(await fs.readdir(dir)).toEqual([]);
  const other = await temporary();
  const link = path.join(dir, "linked");
  await fs.symlink(other, link, process.platform === "win32" ? "junction" : "dir");
  await expect(init(ctx, link, {})).rejects.toMatchObject({ exitCode: 6 });
  await expect(init(ctx, path.join(link, "nested"), {})).rejects.toMatchObject({ exitCode: 6 });
  expect(await fs.readdir(other)).toEqual([]);
});

it.runIf(process.platform === "win32")("fails closed when native Windows attribute checks mark or cannot inspect project paths", async () => {
  const dir = path.join(await temporary(), "reparse");
  const ctx = await context(undefined);
  const spy = vi.spyOn(childProcess, "execFile").mockImplementation(((...args: any[]) => ({
    stdin: { on() { return this; }, end(data: string) {
      args.at(-1)(null, JSON.stringify(JSON.parse(data).map(() => 0x400)), "");
    } },
  })) as any);
  await expect(init(ctx, dir, {})).rejects.toMatchObject({ exitCode: 6, code: "PATH_UNSAFE" });
  expect(await fs.readdir(path.dirname(dir))).toEqual([]);
  spy.mockImplementationOnce(((...args: any[]) => {
    queueMicrotask(() => args.at(-1)(new Error("PowerShell unavailable"), "", ""));
    return { stdin: { on() { return this; }, end() {} } } as any;
  }) as any);
  await expect(init(ctx, dir, {})).rejects.toMatchObject({ exitCode: 6, code: "PATH_UNSAFE" });
  expect(await fs.readdir(path.dirname(dir))).toEqual([]);
});

it("refuses protected output folders before creating the requested directory", async () => {
  const dir = await temporary();
  const ctx = await context(undefined);
  await expect(init(ctx, path.join(dir, ".qbg-stage"), {})).rejects.toMatchObject({ exitCode: 6 });
  await expect(init(ctx, path.join(dir, ".git"), {})).rejects.toMatchObject({ exitCode: 6 });
  for (const marker of ["generation-manifest.json", ".qbg-manifest.json", "blueprint.json"]) {
    const file = path.join(dir, marker);
    await fs.writeFile(file, "{}");
    await expect(init(ctx, path.join(dir, "nested"), {})).rejects.toMatchObject({ exitCode: 6 });
    expect(await fs.readdir(dir)).toEqual([marker]);
    await fs.unlink(file);
  }
  await fs.mkdir(path.join(dir, "project"));
  await fs.writeFile(path.join(dir, "project", "blueprint.json"), "{}");
  await expect(init(ctx, path.join(dir, "nested"), {})).rejects.toMatchObject({ exitCode: 6 });
  expect(await fs.readdir(dir)).toEqual(["project"]);
});

it("rolls back only owned files if another writer arrives before blueprint publication", async () => {
  const dir = path.join(await temporary(), "collide");
  const ctx = await context(undefined);
  const original = project.createProject;
  vi.spyOn(project, "createProject").mockImplementationOnce(async (...args) => {
    await fs.writeFile(path.join(args[0], "other.txt"), "keep", { flag: "wx" });
    return original(...args);
  });
  await expect(init(ctx, dir, {})).rejects.toMatchObject({ code: "DIRECTORY_UNSUITABLE", exitCode: 6 });
  expect(await fs.readdir(dir)).toEqual(["blueprint"]);
  expect(await fs.readFile(path.join(dir, "blueprint", "other.txt"), "utf8")).toBe("keep");
});

it("reports an unverified commit without discarding the saved blueprint or edited trust", async () => {
  const dir = await temporary();
  const ctx = await context(undefined);
  const trust = path.join(dir, "trust.json");
  const original = project.createProject;
  vi.spyOn(project, "createProject").mockImplementationOnce(async (...args) => {
    const result = await original(...args);
    await fs.writeFile(trust, "changed");
    return result;
  });
  await expect(init(ctx, dir, {})).rejects.toMatchObject({
    code: "TRUST_CHANGED", exitCode: 6, data: { trust, writeState: "committed-unverified" },
  });
  expect(await fs.readFile(trust, "utf8")).toBe("changed");
  expect(JSON.parse(await fs.readFile(path.join(dir, "blueprint", "blueprint.json"), "utf8")).schemaVersion).toBe(2);
});
