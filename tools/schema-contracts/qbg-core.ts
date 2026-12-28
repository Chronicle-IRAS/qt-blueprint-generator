import { createHash } from "node:crypto";
import { constants } from "node:fs";
import { lstat, open, readFile } from "node:fs/promises";
import { basename, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { BlueprintPathError, blueprintDirectory, localPathChain, rejectNativeReparsePoints } from "./blueprint-store-paths.js";
import { indexJsonValueSpans, JsonSpanError, JSON_SPAN_LIMITS } from "./json-value-spans.js";
import { PluginRegistry } from "./plugin-registry.js";
import type { Diagnostic } from "./semantic-validator.js";

export interface Source { file: string; sourceText: string; sha256: string }
export interface Context {
  registry: PluginRegistry;
  bundle: { descriptors: unknown[]; trustedLocks: unknown[] };
  trust: string;
}
export interface Result { data: unknown; diagnostics?: readonly Diagnostic[] }
// Commands with dedicated pages already include their own counts and cursor.
export function compact(reply: Envelope): Envelope {
  if (reply.diagnostics.length <= 32 || (isRecord(reply.data) && "page" in reply.data)) return reply;
  return { ...reply, diagnosticCount: reply.diagnostics.length, diagnostics: reply.diagnostics.slice(0, 32) };
}
export interface Envelope extends Result {
  ok: boolean;
  command: string;
  exitCode: number;
  diagnostics: readonly Diagnostic[];
  diagnosticCount?: number;
  error?: { code: string; message: string };
}

export class QbgError extends Error {
  constructor(
    readonly exitCode: number, readonly code: string, message: string,
    readonly diagnostics: readonly Diagnostic[] = [], readonly data: unknown = null,
  ) { super(message); }
}

export function failure(command: string, reason: unknown): Envelope {
  const e = reason instanceof QbgError ? reason :
    reason instanceof Error && "code" in reason && /^E[A-Z]+$/.test(String(reason.code))
      ? new QbgError(3, String(reason.code), reason.message)
      : new QbgError(1, "INTERNAL", "Unexpected qbg failure");
  const error = { code: e.code, message: e.message };
  const paged = isRecord(e.data) && "page" in e.data;
  return compact({ ok: false, command, exitCode: e.exitCode, data: e.data, error,
    diagnostics: e.diagnostics.length || paged ? e.diagnostics : [{ ...error, severity: "error", path: "" }] });
}

export function usage(message: string): never { throw new QbgError(2, "USAGE", message); }

export function localPath(input: string): string {
  if (!input || input.includes("\0") || /^[\\/]{2}/.test(input) || /^[A-Za-z]:(?![\\/])/.test(input))
    throw new QbgError(3, "PATH_UNSAFE", "Expected an unambiguous local path");
  try { return blueprintDirectory(resolve(input)); }
  catch { throw new QbgError(3, "PATH_UNSAFE", "Expected a local path without reserved names"); }
}

// Reads support loose fixture files too. Writes are further restricted by the
// preserving store to isolated blueprint.json files with a verified baseline.
async function fileInfo(file: string) {
  const parts = localPathChain(file);
  for (const part of parts) {
    const stat = await lstat(part, { bigint: true });
    if (part === file && stat.isFile() && stat.nlink === 1n) {
      try { await rejectNativeReparsePoints(parts); }
      catch (error) {
        if (error instanceof BlueprintPathError) throw new QbgError(3, "PATH_UNSAFE", error.message);
        throw error;
      }
      return stat;
    }
    if (!stat.isDirectory() || part === file)
      throw new QbgError(3, "PATH_UNSAFE", "Expected a regular file without links: " + file);
  }
  throw new QbgError(3, "PATH_UNSAFE", "Invalid file path");
}

export async function inspectPath(input: string): Promise<string> {
  const root = localPath(input);
  for (const folder of ["", "blueprint", "project"]) {
    const file = join(root, folder, "blueprint.json");
    try { await fileInfo(file); return file; }
    catch (e) { if ((e as NodeJS.ErrnoException).code !== "ENOENT") throw e; }
  }
  throw new QbgError(3, "PROJECT_MISSING", "No blueprint.json found in " + root + " or its blueprint/ or project/ subdirectory");
}

const limit = JSON_SPAN_LIMITS.sourceLength;

export function decode(input: Uint8Array, exitCode: number): string {
  if (input.byteLength > limit) throw new QbgError(exitCode, "RESOURCE_LIMIT", "Input exceeds 8 MiB");
  try {
    const text = new TextDecoder("utf-8", { fatal: true, ignoreBOM: true }).decode(input);
    if (!text.startsWith("\ufeff")) return text;
  } catch { /* shared encoding diagnostic */ }
  throw new QbgError(exitCode, "ENCODING_INVALID", "Use UTF-8 without BOM");
}

export async function readText(file: string, exitCode: number): Promise<string> {
  const before = await fileInfo(file);
  if (before.size > limit) throw new QbgError(exitCode, "RESOURCE_LIMIT", basename(file) + " exceeds 8 MiB");
  const handle = await open(file, constants.O_RDONLY | (constants.O_NOFOLLOW ?? 0) | (constants.O_NONBLOCK ?? 0));
  try {
    const stat = await handle.stat({ bigint: true });
    const changed = () => new QbgError(3, "INPUT_CHANGED", "Input changed during read: " + file);
    if (!stat.isFile() || stat.nlink !== 1n || stat.dev !== before.dev || stat.ino !== before.ino || stat.size !== before.size) throw changed();
    const bytes = Buffer.alloc(Number(stat.size) + 1);
    let used = 0;
    while (used < bytes.length) {
      const { bytesRead } = await handle.read(bytes, used, bytes.length - used, null);
      if (bytesRead === 0) break;
      used += bytesRead;
    }
    const after = await fileInfo(file);
    if (used !== Number(stat.size) || stat.dev !== after.dev || stat.ino !== after.ino || stat.mtimeNs !== after.mtimeNs)
      throw changed();
    return decode(bytes.subarray(0, used), exitCode);
  } finally { await handle.close(); }
}

export function checkedJson(text: string, exitCode: number): unknown {
  try {
    const parsed = JSON.parse(text);
    indexJsonValueSpans(text);
    return parsed;
  } catch (e) {
    if (e instanceof JsonSpanError) throw new QbgError(exitCode, e.code, e.message);
    // Never echo a parser excerpt: a malformed file can contain secrets.
    const location = e instanceof SyntaxError && /\(line (\d+) column (\d+)\)$/.exec(e.message);
    const code = "JSON_PARSE_ERROR";
    const message = "Invalid JSON" + (location ? " at line " + location[1] + ", column " + location[2] : "");
    const hint = "Supply one JSON value with double-quoted keys and no trailing commas.";
    const diagnostic = { code, message, severity: "error" as const, path: "", hint };
    throw new QbgError(exitCode, code, message, [diagnostic]);
  }
}

export async function sourceFile(file: string): Promise<Source> {
  const sourceText = await readText(file, 4);
  checkedJson(sourceText, 4);
  return { file, sourceText, sha256: createHash("sha256").update(sourceText).digest("hex") };
}

const isRecord = (value: unknown): value is Record<string, unknown> =>
  typeof value === "object" && value !== null && !Array.isArray(value);

export async function context(trust: string | undefined, source?: Source): Promise<Context> {
  // A document can select a known catalog, never supply its own authority.
  // In particular, never auto-load a trust.json found beside the project.
  let name = "builtin";
  let declarations: unknown;
  if (trust !== undefined) {
    name = localPath(trust);
    declarations = checkedJson(await readText(name, 3), 3);
  } else {
    const path = fileURLToPath(new URL("../../examples/blueprint-v2-editor/", import.meta.url));
    const requested = source ? JSON.parse(source.sourceText)?.pluginLocks : undefined;
    const legacy = Array.isArray(requested) && requested.some(
      lock => isRecord(lock) && lock.pluginId === "org.blueprint.qt" && lock.version === "0.1.0");
    if (legacy) name = "builtin-legacy";
    declarations = checkedJson(await readFile(join(path, legacy ? "trust.json" : "pipeline.json"), "utf8"), 3);
  }
  if (!isRecord(declarations) || !Array.isArray(declarations.descriptors) || !Array.isArray(declarations.trustedLocks))
    throw new QbgError(3, "TRUST_INVALID", "Trust input must contain descriptors and trustedLocks arrays");
  const { descriptors, trustedLocks } = declarations;
  const registry = new PluginRegistry();
  const { diagnostics } = registry.register(descriptors, trustedLocks);
  if (diagnostics.length) throw new QbgError(3, "REGISTRY_INVALID", "Cannot register the trusted declarations", diagnostics);
  return { registry, bundle: { descriptors, trustedLocks }, trust: name };
}
