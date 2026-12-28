import { createHash } from "node:crypto";
import { isAbsolute, join, relative, sep } from "node:path";
import { gzipSync } from "node:zlib";
import { checkedJson, localPath, QbgError, readText } from "./qbg-core.js";
import { checkSamples } from "./qbg-plugin-samples.js";
import type { CheckedPlugin } from "./qbg-plugin-validation.js";

interface Entry { path: string; sha256: string; bytes: number }
export interface PluginPackData {
  archive: string; sha256: string; bytes: number; dryRun: boolean;
  pluginId: string; version: string; files: Entry[];
}

const digest = (input: string | Uint8Array) => createHash("sha256").update(input).digest("hex");

function archiveName(pluginId: string, version: string): string {
  if ([pluginId, version].some(s => /[\\/\x00-\x1f:]|^\.\.?$/.test(s)))
    throw new QbgError(6, "PATH_UNSAFE", "Plugin ID and version must not contain path components.");
  const name = "qbg-" + pluginId + "-" + version.replaceAll("+", "_2b") + ".tar.gz";
  return /^[a-z0-9._-]{1,160}$/i.test(name) && !name.includes("..")
    ? name : "qbg-" + digest(JSON.stringify([pluginId, version])) + ".tar.gz";
}

// Check both the raw text and decoded JSON, including escaped field names.
// Never quote a matched value in an error or silently change the payload.
function screen(file: string, text: string, json?: unknown) {
  const prefix = /\b(?:sk-[\w-]{6,}|gh[pousr]_\w{10,}|github_pat_|AKIA[A-Z0-9]{16}|AIza[\w-]{20,}|Bearer\s+[\w.+/=-]{6,}|eyJ[\w-]{8,}\.[\w-]{8,}\.[\w-]{8,})|-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----|:\/\/[^\s/:]+:[^\s@/]+@|\0/i;
  // Like project snapshots, distinguish literals from widgets and calls such
  // as "password = new QLineEdit(this)" or "token = decode()".
  const field = /(?:^|[^\p{L}\p{N}])(?:(?:api|access)[ _-]?(?:key|token)|private[ _-]?key|(?:auth(?:orization)?|refresh|bearer)[ _-]?token|client[ _-]?secret|authorization|password|passwd|passphrase|secret|token|密码|密钥)\\*["']?\s*[:=]\s*/giu;
  const quoted = /^(?:(?:(?:QString(?:Literal|::from(?:Utf8|Latin1|StdString))?|std::string|QByteArray(?:Literal)?|QLatin1String(?:View)?)\s*)?[({]\s*)?(?:u8|[uUL])?R?\\*["'][^"']/i;
  const bare = /^(?!nullptr\b|[=:])[^\s,;'"\\(){}\[\]<>]{6,}(?![ \t]+\([ \t]*\)[ \t]*;)(?=$|[\s,;'"\\)\]}])/i;
  function suspect(s: string) {
    if (prefix.test(s)) return true;
    for (const match of s.matchAll(field)) {
      const value = s.slice(match.index + match[0].length);
      if (quoted.test(value) || bare.test(value) || /^basic\s+[a-z0-9+/=]{4,}/i.test(value)) return true;
    }
    return false;
  }
  if (suspect(text) || (json !== undefined && suspect(JSON.stringify(json)))) {
    const code = "PLUGIN_SENSITIVE_DATA";
    const message = "Possible credentials or non-text data in " + file;
    const hint = "Remove private values from the plugin files before packaging.";
    const diagnostic = { code, message, file, path: "", severity: "error" as const, hint };
    throw new QbgError(6, code, message, [diagnostic]);
  }
}

// Only the four short, fixed ASCII names below can reach this USTAR writer.
// No filesystem metadata, directory entries, links or timestamps are copied.
function archive(entries: readonly { path: string; body: Buffer }[]): Buffer {
  const blocks: Buffer[] = [];
  const octal = (n: number, digits: number) => n.toString(8).padStart(digits, "0") + "\0";
  for (const { path, body } of entries) {
    const header = Buffer.alloc(512);
    header.write(path, 0, "ascii");
    header.write(octal(0o644, 7), 100);
    for (const offset of [108, 116, 329, 337]) header.write(octal(0, 7), offset);
    header.write(octal(body.length, 11), 124);
    header.write(octal(0, 11), 136);
    header.fill(0x20, 148, 156);
    header.write("0", 156);
    header.write("ustar\0", 257);
    header.write("00", 263);
    header.write(octal(header.reduce((total, byte) => total + byte, 0), 6) + " ", 148);
    blocks.push(header, body, Buffer.alloc((512 - body.length % 512) % 512));
  }
  blocks.push(Buffer.alloc(1024));
  const gzip = gzipSync(Buffer.concat(blocks), { level: 9 });
  gzip.fill(0, 4, 8); // MTIME
  gzip[9] = 255; // OS unspecified, independent of the build host
  return gzip;
}

// Preparation is read-only. The caller publishes the verified bytes once the
// isolated validation worker has completed, with the same policy for previews.
export async function preparePluginPack(plugin: CheckedPlugin, out: string, dryRun: boolean):
    Promise<{ data: PluginPackData; files: Record<string, Uint8Array> }> {
  if (out.split(/[\\/]/).includes("..")) throw new QbgError(6, "PATH_UNSAFE", "Parent traversal is not allowed.");
  let dest: string;
  try { dest = localPath(out); }
  catch { throw new QbgError(6, "PATH_UNSAFE", "Choose a local output directory without reserved names."); }
  const delta = relative(plugin.directory.toLowerCase(), dest.toLowerCase());
  if (!isAbsolute(delta) && delta !== ".." && !delta.startsWith(".." + sep))
    throw new QbgError(6, "PATH_UNSAFE", "Choose an output directory outside the plugin.");
  const { pluginId, version, dependencies } = plugin.descriptor.manifest;
  const name = archiveName(pluginId, version);

  // A fixed allowlist excludes caches, credentials and unreferenced files.
  // Compare the descriptor with the validated input and use these same bytes throughout.
  const [descriptor, samples, readme] = await Promise.all(
    ["plugin.json", "tests.json", "README.md"].map(path => readText(join(plugin.directory, path), 4)),
  ).catch(error => {
    if (error instanceof QbgError && error.code === "PATH_UNSAFE") throw new QbgError(6, error.code, error.message);
    throw error;
  });
  if (descriptor !== plugin.text)
    throw new QbgError(6, "INPUT_CHANGED", "plugin.json changed after validation. Check the plugin again.");
  screen("plugin.json", descriptor, plugin.descriptor);
  screen("tests.json", samples, checkedJson(samples, 4));
  screen("README.md", readme);
  checkSamples(plugin, samples);

  const entries = [
    { path: "plugin.json", body: Buffer.from(descriptor) },
    { path: "tests.json", body: Buffer.from(samples) },
    { path: "README.md", body: Buffer.from(readme) },
  ];
  const describe = ({ path, body }: typeof entries[number]): Entry =>
    ({ path, bytes: body.length, sha256: digest(body) });
  const files = entries.map(describe);
  const manifest = {
    formatVersion: 1, pluginId, version,
    dependencies: dependencies.map(d => ({ pluginId: d.pluginId, version: d.version })), files,
  };
  const index = { path: "package-manifest.json", body: Buffer.from(JSON.stringify(manifest, null, 2) + "\n") };
  const bytes = archive([...entries, index]);
  return {
    data: {
      archive: join(dest, name), sha256: digest(bytes), bytes: bytes.length,
      dryRun, pluginId, version, files: [...files, describe(index)],
    },
    files: { [name]: bytes },
  };
}
