// Offline assembly. npm ci --ignore-scripts verifies package tarballs before
// this step. Read only from a fresh build and the supplied license directory.
import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import {
  lstatSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, realpathSync,
  renameSync, rmSync, writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, relative, resolve } from "node:path";
import { setTimeout as wait } from "node:timers/promises";
import { isDeepStrictEqual } from "node:util";
import { notices, packageNotices } from "./notices.mjs";

const digest = data => createHash("sha256").update(data).digest("hex");
const json = value => JSON.stringify(value, null, 2) + "\n";

function check(path, dir = false) {
  const stat = lstatSync(path);
  if ((dir ? !stat.isDirectory() : !stat.isFile() || stat.nlink !== 1) ||
      relative(path, realpathSync.native(path))) throw new Error(`Unsafe input: ${path}`);
}

function read(path) {
  check(path);
  return readFileSync(path);
}

function* files(dir, prefix = "") {
  check(dir, true);
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const name = entry.name;
    if (name === "node_modules" || (name.startsWith(".") && name !== ".manifest.json")) continue;
    if (entry.isDirectory()) {
      if (!/^(?:__tests__|tests?|specs?|fixtures?|examples?|benchmarks?|scripts|docs)$/i.test(name))
        yield* files(join(dir, name), prefix + name + "/");
    } else if (entry.isFile()) yield prefix + name;
    else throw new Error(`Unsafe input: ${prefix}${name}`);
  }
}

function runtimeFile(name, file) {
  if (!/^[\w@./-]+$/.test(file)) return false;
  if (file === "package.json" || file.endsWith("/package.json")) return true;
  if (name === "@earendil-works/pi-ai" && file === "dist/cli.js") return false;
  if (name === "ajv" && /^dist\/refs\/.*\.json$/.test(file)) return true;
  if (name === "protobufjs" && /^google\/.*\.json$/.test(file)) return true;
  if (/\.(?:node|dll|exe)$/i.test(file)) throw new Error(`Review native code in ${name}`);
  return /\.[cm]?js$/.test(file) && !/(^|[/.])(?:test|spec|fixture|benchmark)\.[cm]?js$/i.test(file);
}

export function dependencies(root) {
  const pkg = JSON.parse(read(join(root, "package.json")));
  const lock = JSON.parse(read(join(root, "package-lock.json")));
  if (lock.lockfileVersion !== 3 || lock.packages[""].name !== pkg.name ||
      lock.packages[""].version !== pkg.version || !isDeepStrictEqual(lock.packages[""].dependencies, pkg.dependencies))
    throw new Error("Inconsistent lockfile");
  for (const [name, version] of Object.entries(pkg.dependencies)) {
    const locked = lock.packages["node_modules/" + name];
    if (locked?.version !== version || locked.dev) throw new Error(`Unpinned dependency: ${name}`);
  }

  const contents = new Map();
  const packages = [];
  for (const path of Object.keys(lock.packages).sort()) {
    const item = lock.packages[path];
    if (!path || item.dev) continue;
    if (!/^(?:node_modules\/(?:@[\w-][\w.-]*\/)?[\w-][\w.-]*\/)+$/.test(path + "/") ||
        item.link || !item.integrity?.startsWith("sha512-")) throw new Error(`Unexpected package: ${path}`);
    const name = path.split("node_modules/").at(-1);
    if (name.startsWith("@types/") || name === "undici-types") continue;
    const dir = join(root, path);
    const list = [...files(dir)].sort();
    const load = file => read(join(dir, file));
    const meta = JSON.parse(load("package.json"));
    if (meta.name !== name || meta.version !== item.version || meta.license !== item.license)
      throw new Error(`Installed package disagrees with lockfile: ${path}`);
    for (const file of list) {
      if (runtimeFile(name, file)) contents.set(path + "/" + file, load(file));
    }
    if (name === "@earendil-works/pi-ai") {
      const data = "dist/providers/data/";
      const index = load(data + ".manifest.json");
      contents.set(path + "/" + data + ".manifest.json", index);
      for (const [file, hash] of Object.entries(JSON.parse(index).files)) {
        if (!/^[\w-]+\.json$/.test(file)) throw new Error("Invalid provider catalog path");
        const bytes = load(data + file);
        if (digest(bytes) !== hash) throw new Error("Provider catalog checksum mismatch");
        contents.set(path + "/" + data + file, bytes);
      }
    }
    const texts = packageNotices(name, list, file => load(file).toString("utf8"));
    packages.push({ path, name, version: item.version, license: item.license, texts });
  }
  return { pkg, contents, packages };
}

const qbgModules = [
  "blueprint-document-editor", "blueprint-document-reader", "blueprint-document-store",
  "blueprint-project", "blueprint-reader-protocol", "blueprint-store-paths", "blueprint-topology",
  "json-value-spans", "plugin-descriptors", "plugin-registry", "qbg-apply-edits", "qbg-apply-ops",
  "qbg-core", "qbg-inspect", "semantic-validator", "validator",
];
export const qbgFiles = [
  ...qbgModules.map(name => "tools/schema-contracts/" + name + ".js"),
  "schemas/blueprint-v2.schema.json", "schemas/plugin-descriptor-v1.schema.json",
  "examples/blueprint-v2-editor/trust.json", "examples/blueprint-v2-editor/pipeline.json",
];

// Do not pick up stale dist files, development declarations or entire projects.
export function addBuild(root, contents) {
  for (const file of files(join(root, "src"))) {
    if (!file.endsWith(".ts") || file.endsWith(".d.ts")) continue;
    const name = "dist/" + file.slice(0, -3) + ".js";
    contents.set(name, read(join(root, name)));
  }
  if (!contents.has("dist/cli.js")) throw new Error("No CLI entry point");
  for (const file of qbgFiles) contents.set("vendor/qbg/" + file, read(join(root, "vendor/qbg", file)));
}

export function smokeTest(executable, cli) {
  const tmp = mkdtempSync(join(tmpdir(), "blueprint agent check-"));
  try {
    const workspace = join(tmp, "workspace");
    const sessions = join(tmp, "sessions");
    mkdirSync(workspace);
    mkdirSync(sessions);
    const env = {
      PATH: "", SystemRoot: process.env.SystemRoot, WINDIR: process.env.SystemRoot,
      USERPROFILE: tmp, HOME: tmp, APPDATA: tmp, LOCALAPPDATA: tmp, TMP: tmp, TEMP: tmp,
    };
    function run(args, input = "") {
      const start = performance.now();
      const result = spawnSync(executable, ["--no-global-search-paths", "--no-addons", cli, ...args], {
        cwd: tmp, env, input, encoding: "utf8", windowsHide: true, timeout: 30000,
      });
      if (result.error || result.status !== 0) throw new Error(`Standalone ${args[0]} failed`, { cause: result.error });
      return { ms: Math.round(performance.now() - start), stdout: result.stdout };
    }
    const help = run(["--help"]);
    if (!help.stdout.includes("serve")) throw new Error("Missing CLI help");
    const service = run(["serve", "--workspace", workspace, "--sessions", sessions], [
      '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":1}}',
      '{"jsonrpc":"2.0","id":2,"method":"shutdown"}', "",
    ].join("\n"));
    const replies = service.stdout.trim().split(/\r?\n/).map(line => JSON.parse(line));
    if (replies.length !== 2 || replies.some(r => r.jsonrpc !== "2.0" || "error" in r) ||
        replies[0].id !== 1 || replies[0].result?.protocolVersion !== 1 ||
        replies[1].id !== 2 || replies[1].result !== null) throw new Error("Invalid standalone handshake");
    return { helpMs: help.ms, initializeShutdownMs: service.ms, emptyPath: true };
  } finally {
    rmSync(tmp, { recursive: true, force: true });
  }
}

export function manifest(contents, packages, version, nodeVersion) {
  return json({
    version, platform: "win32-x64", nodeVersion,
    packages: packages.map(({ name, version, path, license }) => ({ name, version, path, license })),
    files: [...contents.keys()].sort().map(path => {
      const data = contents.get(path);
      return { path, bytes: Buffer.byteLength(data), sha256: digest(data) };
    }),
  });
}

// Windows can briefly keep the directory busy after the staged node.exe exits.
async function retryBusy(operation, pause) {
  for (let delay = 50; ; delay *= 2) {
    try { return operation(); }
    catch (error) {
      if (delay > 1600 || !["EPERM", "EACCES", "EBUSY"].includes(error.code)) throw error;
      await pause(delay);
    }
  }
}

function identity(dir) {
  const stat = lstatSync(dir, { bigint: true, throwIfNoEntry: false });
  if (!stat?.isDirectory() || relative(dir, realpathSync.native(dir))) return;
  return `${stat.dev}:${stat.ino}:${stat.birthtimeNs}`;
}

export async function publish(output, prepare, { move = renameSync, pause = wait } = {}) {
  function vacant() {
    if (lstatSync(output, { throwIfNoEntry: false })) throw new Error("Output must be a new directory");
  }
  check(dirname(output), true);
  vacant();
  const stage = mkdtempSync(join(dirname(output), ".blueprint-agent-"));
  const original = identity(stage);
  if (!original) throw new Error("Unsafe staging directory");
  try {
    const result = prepare(stage);
    await retryBusy(() => {
      if (identity(stage) !== original) throw new Error("Staging directory changed");
      vacant();
      move(stage, output);
    }, pause);
    return result;
  } catch (error) {
    try {
      await retryBusy(() => {
        if (identity(stage) === original) rmSync(stage, { recursive: true });
      }, pause);
    } catch (cleanup) {
      throw new AggregateError([error, cleanup], "Packaging and staging cleanup both failed");
    }
    throw error;
  }
}

function assemble(stage, licenses) {
  const root = dirname(import.meta.dirname);
  const { pkg, contents, packages } = dependencies(root);
  addBuild(root, contents);
  const license = name => read(join(licenses, name + ".txt")).toString("utf8");
  const nodeVersion = process.versions.node;
  contents.set("THIRD-PARTY-NOTICES.txt", notices(packages, nodeVersion, {
    node: license("node"), pi: license("pi"), proxy: license("proxy"),
  }));
  contents.set("LICENSE", read(resolve(root, "../../LICENSE")));
  contents.set("package.json", json({ name: pkg.name, version: pkg.version, type: "module" }));
  contents.set("node.exe", read(process.execPath));
  const inventory = manifest(contents, packages, pkg.version, nodeVersion);
  contents.set("manifest.json", inventory);
  let bytes = 0;
  for (const [name, data] of contents) {
    const path = join(stage, name);
    mkdirSync(dirname(path), { recursive: true });
    writeFileSync(path, data, { flag: "wx" });
    bytes += Buffer.byteLength(data);
  }
  const results = smokeTest(join(stage, "node.exe"), join(stage, "dist/cli.js"));
  return {
    nodeVersion, bytes, files: contents.size, dependencies: packages.length,
    uniqueDependencies: new Set(packages.map(p => p.name + "@" + p.version)).size,
    manifestSha256: digest(inventory), ...results,
  };
}

if (import.meta.main) {
  if (process.argv.length !== 4) throw new Error("Usage: node scripts/package-windows.mjs <new-directory> <licenses>");
  const [major, minor, patch] = process.versions.node.split(".").map(Number);
  if (process.platform !== "win32" || process.arch !== "x64" || major !== 24 || minor < 18 || (minor === 18 && patch < 1))
    throw new Error("Use trusted Windows x64 Node.js >=24.18.1 <25");
  const licenses = resolve(process.argv[3]);
  console.log(json(await publish(resolve(process.argv[2]), stage => assemble(stage, licenses))));
}
