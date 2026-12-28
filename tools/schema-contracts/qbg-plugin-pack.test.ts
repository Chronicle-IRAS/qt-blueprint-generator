import { createHash } from "node:crypto";
import { link, mkdir, mkdtemp, readFile, realpath, rm, unlink, utimes, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { gunzipSync } from "node:zlib";
import { afterEach, expect, it, vi } from "vitest";
import { context, failure } from "./qbg-core.js";
import { publishPluginFiles } from "./qbg-plugin-files.js";
import { preparePluginPack } from "./qbg-plugin-pack.js";
import { scaffold } from "./qbg-plugin-scaffold.js";
import { checkDescriptor, type CheckedPlugin } from "./qbg-plugin-validation.js";

vi.setConfig({ testTimeout: 90_000 });
const roots: string[] = [];
afterEach(async () => {
  for (const root of roots.splice(0)) await rm(root, { recursive: true, force: true });
});

async function sample(extra: Record<string, unknown> = {}) {
  const root = await realpath(await mkdtemp(join(tmpdir(), "qbg-pack-")));
  roots.push(root);
  const dir = join(root, "插件 示例"), out = join(root, "release");
  await mkdir(dir);
  const files = scaffold({ id: "org.example.pack", name: "中文", version: "1.2.3-rc.1+build.7", type: "node" });
  const descriptor = JSON.parse(files["plugin.json"]);
  descriptor.manifest.dependencies = [{ pluginId: "org.blueprint.core", version: "0.1.0" }];
  files["plugin.json"] = JSON.stringify({ ...descriptor, ...extra }, null, 2) + "\r\n";
  files["README.md"] = "居".repeat(170) + "\r\n"; // Exactly one tar block in UTF-8.
  for (const [file, text] of Object.entries(files)) await writeFile(join(dir, file), text);
  const plugin = checkDescriptor(files["plugin.json"], join(dir, "plugin.json"), await context(undefined));
  return { dir, out, files, plugin };
}

async function pack(plugin: CheckedPlugin, out: string, dryRun = false) {
  const result = await preparePluginPack(plugin, out, dryRun);
  await publishPluginFiles(out, result.files, dryRun, "pack");
  return result.data;
}

const sha = (body: Buffer) => createHash("sha256").update(body).digest("hex");

it("packs only fixed regular files, with reproducible USTAR headers, bytes and detached digests", async () => {
  const { dir, out, files, plugin } = await sample();
  await writeFile(join(dir, ".env"), "PASSWORD=excluded");
  await mkdir(join(dir, "cache"));
  await writeFile(join(dir, "cache", "state"), "ignored cache");
  await writeFile(join(dir, "package-manifest.json"), "unverified manifest");
  const plan = await pack(plugin, out, true);
  expect(plan.archive).toBe(join(out, "qbg-org.example.pack-1.2.3-rc.1_2bbuild.7.tar.gz"));
  await expect(readFile(plan.archive)).rejects.toMatchObject({ code: "ENOENT" });
  await utimes(join(dir, "tests.json"), 123, 456);
  const result = await pack(plugin, out);
  expect(result).toEqual({ ...plan, dryRun: false });
  const archive = await readFile(result.archive);
  expect(sha(archive)).toBe(result.sha256);
  expect(archive.length).toBe(result.bytes);
  expect(archive.readUInt32LE(4)).toBe(0);
  expect(archive[9]).toBe(255);

  const tar = gunzipSync(archive);
  const names = ["plugin.json", "tests.json", "README.md", "package-manifest.json"];
  expect(result.files.map(f => f.path)).toEqual(names);
  let cursor = 0;
  for (const entry of result.files) {
    const h = tar.subarray(cursor, cursor + 512);
    expect(h.toString("ascii", 0, 100).split("\0")[0]).toBe(entry.path);
    expect(h.toString("ascii", 257, 265)).toBe("ustar\0" + "00");
    expect(h.toString("ascii", 156, 157)).toBe("0");
    const octal = (start: number, size: number) => parseInt(h.toString("ascii", start, start + size), 8);
    expect(octal(100, 8)).toBe(0o644);
    expect(octal(136, 12)).toBe(0);
    const sum = h.reduce((n, byte, i) => n + (i >= 148 && i < 156 ? 32 : byte), 0);
    expect(octal(148, 8)).toBe(sum);
    const size = octal(124, 12);
    cursor += 512;
    const body = tar.subarray(cursor, cursor + size);
    expect(entry).toMatchObject({ bytes: size, sha256: sha(body) });
    if (entry.path === "package-manifest.json") {
      expect(JSON.parse(body.toString())).toEqual({
        formatVersion: 1, pluginId: result.pluginId, version: result.version,
        dependencies: [{ pluginId: "org.blueprint.core", version: "0.1.0" }], files: result.files.slice(0, 3),
      });
    } else expect(body.toString()).toBe(files[entry.path]);
    cursor += Math.ceil(size / 512) * 512;
  }
  expect(tar.subarray(cursor)).toEqual(Buffer.alloc(1024));
  await expect(pack(plugin, out)).rejects.toMatchObject({ exitCode: 6 });
  expect(sha(await readFile(result.archive))).toBe(result.sha256);
});

it("refuses nested destinations, traversal, linked files and changed inputs without publication", async () => {
  const { dir, plugin, out, files } = await sample();
  for (const blocked of [dir, join(dir, "build"), out + "/../other", join(out, "NUL")])
    await expect(pack(plugin, blocked)).rejects.toMatchObject({ exitCode: 6, code: "PATH_UNSAFE" });
  const readme = join(dir, "README.md");
  await link(readme, join(dir, "another.md"));
  await expect(pack(plugin, out)).rejects.toMatchObject({ exitCode: 6, code: "PATH_UNSAFE" });
  await unlink(join(dir, "another.md"));
  await writeFile(plugin.file, files["plugin.json"] + " ");
  await expect(pack(plugin, out)).rejects.toMatchObject({ exitCode: 6, code: "INPUT_CHANGED" });
  await writeFile(plugin.file, files["plugin.json"]);
  const suite = JSON.parse(files["tests.json"]);
  suite.cases[0].ports[0].direction = "out";
  await writeFile(join(dir, "tests.json"), JSON.stringify(suite));
  await expect(pack(plugin, out)).rejects.toMatchObject({ exitCode: 5, code: "SAMPLE_PORT_MISMATCH" });
  await expect(realpath(out)).rejects.toMatchObject({ code: "ENOENT" });
});

it.each(["plugin.json", "tests.json", "README.md"])("screens %s without echoing secrets", async file => {
  const marker = "synthetic-do-not-emit";
  const { dir, out, plugin, files } = await sample(file === "plugin.json" ? { apiKey: marker } : {});
  if (file === "tests.json") await writeFile(join(dir, file), files[file].replace("Hello", "\\u0073k-" + marker));
  if (file === "README.md") await writeFile(join(dir, file), "Authorization: Bearer " + marker);
  const reply = await pack(plugin, out).catch(e => failure("plugins pack", e));
  expect(reply).toMatchObject({ exitCode: 6, error: { code: "PLUGIN_SENSITIVE_DATA" }, diagnostics: [{ file }] });
  expect(JSON.stringify(reply)).not.toContain(marker);
  await expect(realpath(out)).rejects.toMatchObject({ code: "ENOENT" });
});

it("allows code examples, short notes and ordinary token settings", async () => {
  const { dir, out, plugin } = await sample({ maxToken: 42, includeToken: false, nextToken: "item", maxAccessToken: 123456 });
  await writeFile(join(dir, "README.md"), [
    "QString token = decode();", "password = new QLineEdit(this);", "// token: none",
    "auto token = currentToken ();", "password = nullptr;", "auto secret = page.findChild<Widget>();",
  ].join("\n"));
  await expect(pack(plugin, out, true)).resolves.toMatchObject({ dryRun: true });
});

it.each([
  "QString token = QStringLiteral(\"demo\");",
  "password = 'test';",
  "// token: synthetic-value (example)",
  "EXAMPLE_API_KEY=synthetic-value",
  "Authorization: Basic ZXhhbXBsZQ==",
])("blocks credential literals in examples, even after an ordinary assignment (%#)", async line => {
  const { dir, out, plugin } = await sample();
  await writeFile(join(dir, "README.md"), "QString token = decode();\n" + line);
  await expect(pack(plugin, out, true)).rejects.toMatchObject({ code: "PLUGIN_SENSITIVE_DATA" });
});

it("checks decoded JSON field names before publication", async () => {
  const { dir, out, plugin, files } = await sample();
  const escaped = files["tests.json"].replace("{", '{"client\\u0053ecret":"synthetic-value",');
  await writeFile(join(dir, "tests.json"), escaped);
  await expect(pack(plugin, out)).rejects.toMatchObject({ code: "PLUGIN_SENSITIVE_DATA" });
  await expect(realpath(out)).rejects.toMatchObject({ code: "ENOENT" });
});
