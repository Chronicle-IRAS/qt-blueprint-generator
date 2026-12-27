// Local test fixture for doc/qbg-plugins.md. Keep this verifier outside the
// archive. Only pass an original that you have reviewed independently.
import { createHash } from "node:crypto";
import { lstatSync, readFileSync, readdirSync, realpathSync, writeFileSync } from "node:fs";
import { basename, dirname, isAbsolute, join, relative, resolve, sep } from "node:path";

const id = "org.example.demo";
const version = "1.0.0";
const sha256 = bytes => createHash("sha256").update(bytes).digest("hex");
const check = (ok, message) => { if (!ok) throw new Error(message); };

function directory(input) {
  const dir = resolve(input);
  for (let p = dir; ; p = dirname(p)) {
    check(lstatSync(p).isDirectory(), "Use ordinary local directories without links.");
    if (p === dirname(p)) break;
  }
  return realpathSync.native(dir);
}

function inside(dir, file) {
  const part = relative(dir, file);
  return !isAbsolute(part) && part !== ".." && !part.startsWith(".." + sep);
}

function read(dir, name) {
  const file = join(dir, name);
  const stat = lstatSync(file);
  check(stat.isFile() && stat.nlink === 1 && stat.size <= 8 * 1024 * 1024,
    "Expected a regular, unlinked file of at most 8 MiB: " + name);
  return readFileSync(file);
}

function json(bytes, name) {
  try {
    return JSON.parse(new TextDecoder("utf-8", { fatal: true, ignoreBOM: true }).decode(bytes));
  } catch { throw new Error("Invalid UTF-8 or JSON in " + name); }
}

function verify(args) {
  check(args.length === 3, "Usage: node qbg-plugin-verify.mjs REVIEWED_DIR UNPACKED_DIR NEW_TRUST.json");
  const original = directory(args[0]);
  const unpacked = directory(args[1]);
  const filename = basename(args[2]);
  check(/\.json$/i.test(filename) && !/[<>:"|?*\\\x00-\x1f]/.test(filename) &&
    !/^(con|prn|aux|nul|com[1-9¹²³]|lpt[1-9¹²³])\./i.test(filename), "Choose a new local .json filename.");
  const output = join(directory(dirname(args[2])), filename);
  check(!inside(original, unpacked) && !inside(unpacked, original) &&
    !inside(original, output) && !inside(unpacked, output), "Use separate directories and an external trust file.");

  const names = ["plugin.json", "tests.json", "README.md"];
  const entries = readdirSync(unpacked);
  check(entries.length === 4 && [...names, "package-manifest.json"].every(n => entries.includes(n)),
    "Unexpected archive contents. Extract into a new, empty directory.");
  const manifest = json(read(unpacked, "package-manifest.json"), "package-manifest.json");
  check(manifest?.formatVersion === 1 && manifest.pluginId === id && manifest.version === version &&
    Array.isArray(manifest.dependencies) && manifest.dependencies.length === 0 &&
    Array.isArray(manifest.files) && manifest.files.length === names.length, "Unexpected demo package manifest.");

  // Only open these fixed names. Never interpret an archive entry as a path.
  const files = new Map();
  for (const name of names) {
    const reference = read(original, name);
    const record = manifest.files.find(entry => entry?.path === name);
    check(record?.bytes === reference.length && record.sha256 === sha256(reference) &&
      read(unpacked, name).equals(reference), "Contents or manifest differ from the reviewed original: " + name);
    files.set(name, reference);
  }

  const bytes = files.get("plugin.json");
  const descriptor = json(bytes, "plugin.json");
  const lock = { pluginId: id, package: id, version, pluginApiVersion: "1.0-draft" };
  check(Object.entries(lock).every(([k, v]) => descriptor?.manifest?.[k] === v) &&
    Array.isArray(descriptor.manifest.dependencies) && descriptor.manifest.dependencies.length === 0 &&
    descriptor.nodeDefinitions?.length === 1 && descriptor.nodeDefinitions[0]?.typeId === id + "/echo",
    "This example only supports the original self-contained demo.");
  // Pin the reviewed descriptor bytes. The archive hash covers a different object.
  const pin = { ...lock, sha256: sha256(bytes) };
  const bundle = '{"descriptors":[' + bytes.toString("utf8") + '],"trustedLocks":[' + JSON.stringify(pin) + ']}\n';
  writeFileSync(output, bundle, { flag: "wx", mode: 0o600 });
  console.log(JSON.stringify({ file: output, pluginId: id, version, sha256: pin.sha256 }));
}

try { verify(process.argv.slice(2)); }
catch (error) { console.error(error.message); process.exitCode = 1; }
