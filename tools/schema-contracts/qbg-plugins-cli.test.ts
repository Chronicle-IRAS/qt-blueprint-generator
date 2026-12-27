import { execFile } from "node:child_process";
import { createHash } from "node:crypto";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, realpathSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { gunzipSync } from "node:zlib";
import { expect, it } from "vitest";
import type { PluginDescriptor } from "./plugin-descriptors.js";
import { qbgBin, runQbg } from "./qbg-test-utils.js";

const files = ["README.md", "plugin.json", "tests.json"];
const hash = (bytes: Buffer) => createHash("sha256").update(bytes).digest("hex");

async function plugins(cwd: string, args: string[], expected = 0) {
  const { status, stdout, stderr, json } = await runQbg(["plugins", ...args], undefined, cwd);
  expect(status, stdout + stderr).toBe(expected);
  expect(stdout.trim().split(/\r?\n/)).toHaveLength(1);
  expect(json).toMatchObject({ command: "plugins " + args[0], exitCode: expected, ok: expected === 0 });
  if (expected) expect(json.diagnostics.length).toBeGreaterThan(0);
  return json.data;
}

// Read just the four flat regular files this format allows. No dependency on
// a host tar executable, and no archive-provided path can escape the test dir.
function unpack(archive: Buffer, destination: string) {
  const tar = gunzipSync(archive, { maxOutputLength: 1024 * 1024 });
  const remaining = new Set([...files, "package-manifest.json"]);
  mkdirSync(destination);
  let offset = 0;
  while (remaining.size) {
    const header = tar.subarray(offset, offset + 512);
    const name = header.toString("utf8", 0, 100).split("\0")[0];
    expect(remaining.delete(name), name).toBe(true);
    expect([0, 48]).toContain(header[156]);
    expect(header.subarray(345, 500).every(b => b === 0)).toBe(true);
    const length = parseInt(header.toString("ascii", 124, 136), 8);
    offset += 512;
    const bytes = tar.subarray(offset, offset + length);
    expect(bytes.length).toBe(length);
    writeFileSync(join(destination, name), bytes, { flag: "wx" });
    offset += Math.ceil(length / 512) * 512;
  }
  expect(tar.length - offset).toBeGreaterThanOrEqual(1024);
  expect(tar.subarray(offset).every(b => b === 0)).toBe(true);
}

it("creates, verifies and ships a plugin that can be tested before granting explicit trust", async () => {
  const root = realpathSync.native(mkdtempSync(join(tmpdir(), "qbg 插件交付 ")));
  try {
    const dir = "中文 节点", out = "离线 包", clean = "独立 复验";
    const pluginId = "org.example.demo", version = "1.2.3";
    const create = ["create", dir, "--id", pluginId, "--name", "文本 回声", "--version", version,
      "--type", "node", "--non-interactive"];
    expect(await plugins(root, [...create, "--dry-run"])).toMatchObject({ dryRun: true, pluginId, version });
    expect(readdirSync(root)).toEqual([]);
    expect(await plugins(root, create)).toMatchObject({ directory: join(root, dir), pluginId, version, dryRun: false });
    expect(readdirSync(join(root, dir)).sort()).toEqual(files);
    const original = readFileSync(join(root, dir, "plugin.json"));
    const descriptor: PluginDescriptor = JSON.parse(original.toString("utf8"));
    const sha256 = hash(original);
    expect(descriptor.manifest).toMatchObject({ pluginId, version });
    expect(descriptor.nodeDefinitions).toHaveLength(1);
    expect(descriptor.nodeDefinitions[0]).toMatchObject({ title: "文本 回声", nodeDefinitionVersion: version });
    expect(descriptor.nodeDefinitions[0].ports.map(p => p.direction).sort()).toEqual(["in", "out"]);

    const untrusted = { pluginId, version, sha256, trusted: false };
    expect(await plugins(root, ["doctor", dir])).toMatchObject({
      ...untrusted, nextSteps: expect.arrayContaining([expect.stringContaining("--trust")]),
    });
    expect(await plugins(root, ["validate", dir])).toMatchObject(untrusted);
    const tested = await plugins(root, ["test", dir]);
    expect(tested).toMatchObject({ ...untrusted, passed: 2, expectedFailures: 1 });
    expect(readFileSync(join(root, dir, "plugin.json"))).toEqual(original);

    writeFileSync(join(root, dir, "unrelated.txt"), "outside the package");
    const pack = ["pack", dir, "--out", out];
    const plan = await plugins(root, [...pack, "--dry-run"]);
    expect(plan.dryRun).toBe(true);
    expect(existsSync(join(root, out))).toBe(false);
    const packed = await plugins(root, pack);
    expect(packed).toMatchObject({ archive: plan.archive, sha256: plan.sha256, dryRun: false });
    expect(readdirSync(join(root, out)).map(file => join(root, out, file))).toEqual([packed.archive]);
    const archive = readFileSync(packed.archive);
    expect(hash(archive)).toBe(packed.sha256);
    unpack(archive, join(root, clean));
    const manifest = JSON.parse(readFileSync(join(root, clean, "package-manifest.json"), "utf8"));
    expect(manifest).toMatchObject({ formatVersion: 1, pluginId, version, dependencies: descriptor.manifest.dependencies });
    expect(manifest.files).toHaveLength(files.length);
    for (const path of files) {
      const bytes = readFileSync(join(root, clean, path));
      expect(bytes).toEqual(readFileSync(join(root, dir, path)));
      expect(manifest.files).toContainEqual({ path, sha256: hash(bytes), bytes: bytes.length });
    }
    expect(await plugins(root, ["test", clean])).toMatchObject({ ...untrusted, passed: 2, expectedFailures: 1 });

    // Pin the independently checked original declaration, never a digest
    // supplied by the archive itself. Trust applies only to selected calls.
    const trust = "trust.json";
    const { package: pkg, pluginApiVersion } = descriptor.manifest;
    const pin = { pluginId, version, package: pkg, pluginApiVersion, sha256 };
    writeFileSync(join(root, trust), JSON.stringify({ descriptors: [descriptor], trustedLocks: [pin] }));
    const explicit = ["--trust", trust];
    expect(await plugins(root, ["validate", clean, ...explicit])).toMatchObject({ pluginId, version, sha256, trusted: true });
    const list = await plugins(root, ["list", ...explicit]);
    expect(list.plugins).toContainEqual(expect.objectContaining({ pluginId, version, nodeTypes: descriptor.manifest.nodeTypes }));
    const details = await plugins(root, ["describe", pluginId, ...explicit]);
    expect(details.nodeDefinitions).toEqual(descriptor.nodeDefinitions);
    expect((await plugins(root, ["list"])).plugins).not.toContainEqual(expect.objectContaining({ pluginId }));
  } finally { rmSync(root, { recursive: true, force: true }); }
}, 120_000);

it("rejects missing arguments without waiting on a non-terminal and refuses conflicting requests", async () => {
  const root = realpathSync.native(mkdtempSync(join(tmpdir(), "qbg 非交互 ")));
  try {
    // Keep the input pipe open. Closing it could hide a wizard waiting for EOF.
    const reply = await new Promise<{ code: unknown; stdout: string }>(resolve => {
      execFile(process.execPath, [qbgBin, "plugins", "create", "demo", "--json"],
        { cwd: root, timeout: 15_000, windowsHide: true },
        (err, stdout) => resolve({ code: err?.code, stdout }));
    });
    expect(reply.code).toBe(2);
    expect(JSON.parse(reply.stdout)).toMatchObject({ ok: false, exitCode: 2, command: "plugins create" });
    await plugins(root, ["create", "demo", "--id", "../invalid", "--non-interactive"], 2);
    expect(readdirSync(root)).toEqual([]);
    const create = ["create", "demo", "--id", "org.example.demo", "--non-interactive"];
    await plugins(root, create);
    const file = join(root, "demo", "plugin.json");
    const descriptor = JSON.parse(readFileSync(file, "utf8"));
    descriptor.nodeDefinitions.push(descriptor.nodeDefinitions[0]);
    const edited = JSON.stringify(descriptor);
    writeFileSync(file, edited);
    await plugins(root, create, 6);
    await plugins(root, ["validate", "demo"], 5);
    await plugins(root, ["pack", "demo", "--out", "dist"], 5);
    expect(readFileSync(file, "utf8")).toBe(edited);
    expect(existsSync(join(root, "dist"))).toBe(false);

    // Errors cross the worker boundary as a bounded reply with the full count.
    descriptor.nodeDefinitions.pop();
    descriptor.nodeDefinitions[0].ports = Array.from({ length: 40 }, (_, i) => ({
      ...descriptor.nodeDefinitions[0].ports[0], id: "p" + i, typeId: "org.example.demo/unknown",
    }));
    writeFileSync(file, JSON.stringify(descriptor));
    const { json, status } = await runQbg(["plugins", "validate", "demo"], undefined, root);
    expect(status).toBe(5);
    expect(json.diagnosticCount).toBe(40);
    expect(json.diagnostics).toHaveLength(32);
    expect(json.diagnostics[31]).toMatchObject({ file, path: "/nodeDefinitions/0/ports/31/typeId", hint: expect.any(String) });
  } finally { rmSync(root, { recursive: true, force: true }); }
}, 60_000);
