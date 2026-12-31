import { createHash, randomUUID } from "node:crypto";
import fs, { type BigIntStats } from "node:fs";
import path from "node:path";
import { AgentError } from "../contracts.ts";
import { checkCancelled, checkText, MAX_ENTRIES, MAX_FILE_BYTES, unsafe } from "./policy.ts";
import { isQtManifest } from "./manifest.ts";
import { rejectNativeReparsePoints } from "./native.ts";

export interface WorkspaceEntry {
  readonly path: string;
  readonly bytes: number;
  readonly identity: string;
  readonly modified: string;
}

export interface WorkspaceFile extends WorkspaceEntry {
  readonly text: string;
  readonly sha256: string;
}

export interface Directory {
  path: string;
  id: string;
}

export function digest(data: string | Buffer): string {
  return createHash("sha256").update(data).digest("hex");
}

export function staleFile(): never {
  throw new AgentError("STALE_FILE", "The file changed. Read it again and request a new preview.");
}

export function staleWorkspace(): never {
  throw new AgentError("STALE_WORKSPACE", "The authorized directory changed. Reopen the workspace.");
}

export function isMissing(error: unknown): boolean {
  return error instanceof Error && "code" in error && error.code === "ENOENT";
}

export async function guarded<T>(action: () => Promise<T>): Promise<T> {
  try {
    return await action();
  } catch (error) {
    if (error instanceof AgentError) throw error;
    if (isMissing(error)) throw new AgentError("FILE_NOT_FOUND", "Workspace entry does not exist.");
    // Never forward operating system details, absolute paths or parser excerpts.
    throw new AgentError("WORKSPACE_IO", "Unable to access a workspace entry safely.");
  }
}

// qbg fileIdentity also includes birth time to detect reused directory entries.
function id(stat: BigIntStats): string {
  return [stat.dev, stat.ino, stat.birthtimeNs].join(":");
}

export function directory(file: string): Directory {
  const stat = fs.lstatSync(file, { bigint: true });
  if (!stat.isDirectory() || stat.isSymbolicLink()) unsafe();
  return { path: file, id: id(stat) };
}

export function verifyDirectories(dirs: readonly Directory[]): void {
  for (const dir of dirs) {
    try {
      if (directory(dir.path).id !== dir.id) staleWorkspace();
    } catch {
      staleWorkspace();
    }
  }
}

export function regularFile(file: string): BigIntStats {
  const stat = fs.lstatSync(file, { bigint: true });
  if (!stat.isFile() || stat.isSymbolicLink() || stat.nlink !== 1n) unsafe();
  if (stat.size > MAX_FILE_BYTES)
    throw new AgentError("FILE_TOO_LARGE", "Workspace files are limited to 256 KiB.");
  return stat;
}

export function describe(relative: string, parents: readonly Directory[], stat: BigIntStats): WorkspaceEntry {
  return Object.freeze({
    path: relative,
    identity: digest([...parents.map(dir => dir.id), id(stat)].join("/")),
    bytes: Number(stat.size),
    modified: stat.mtimeNs + ":" + stat.ctimeNs,
  });
}

function same(before: BigIntStats, after: BigIntStats): void {
  if (!after.isFile() || after.nlink !== 1n || id(before) !== id(after) || before.size !== after.size ||
      before.mtimeNs !== after.mtimeNs || before.ctimeNs !== after.ctimeNs || before.mode !== after.mode) staleFile();
}

// A fixed-size read avoids unbounded allocation even if another writer grows
// the file after lstat. Compare the opened handle with the path at both ends.
function readBytes(file: string, expected: BigIntStats): Buffer {
  const fd = fs.openSync(file, fs.constants.O_RDONLY | (fs.constants.O_NOFOLLOW ?? 0) |
    (fs.constants.O_NONBLOCK ?? 0));
  try {
    same(expected, fs.fstatSync(fd, { bigint: true }));
    const data = Buffer.alloc(Number(expected.size) + 1);
    let offset = 0;
    while (offset < data.length) {
      const count = fs.readSync(fd, data, offset, data.length - offset, null);
      if (!count) break;
      offset += count;
    }
    if (offset !== Number(expected.size)) staleFile();
    same(expected, fs.fstatSync(fd, { bigint: true }));
    same(expected, regularFile(file));
    return data.subarray(0, offset);
  } finally {
    fs.closeSync(fd);
  }
}

export function readSnapshot(relative: string, parents: readonly Directory[], expected: BigIntStats): WorkspaceFile {
  verifyDirectories(parents);
  const file = path.join(parents.at(-1)!.path, path.posix.basename(relative));
  const bytes = readBytes(file, expected);
  verifyDirectories(parents);
  let text: string;
  try {
    text = new TextDecoder("utf-8", { fatal: true, ignoreBOM: true }).decode(bytes);
  } catch {
    throw new AgentError("ENCODING_INVALID", "Workspace file is not valid UTF-8.");
  }
  checkText(text);
  return Object.freeze({ ...describe(relative, parents, expected), text, sha256: digest(bytes) });
}

export function compareSnapshot(previous: WorkspaceFile, current: WorkspaceFile): void {
  if (previous.identity !== current.identity || previous.modified !== current.modified ||
      previous.sha256 !== current.sha256 || previous.path !== current.path) staleFile();
}

// Match the isolated qbg blueprint store. Never enumerate directories above
// the authorization boundary, or follow a manifest's path to another file.
function checkStore(parents: readonly Directory[], owned?: string): void {
  const folder = parents.at(-1)!.path;
  for (const dir of parents) {
    const handle = fs.opendirSync(dir.path);
    try {
      let count = 0;
      for (let entry; (entry = handle.readSync()); ) {
        const name = entry.name.toLowerCase();
        if (++count > MAX_ENTRIES || name === "generation-manifest.json" || name === ".qbg-manifest.json" ||
            (dir.path !== folder && name === "blueprint.json") ||
            (dir.path === folder && entry.name !== "blueprint.json" && entry.name !== owned)) unsafe();
      }
    } finally {
      handle.closeSync();
    }
  }
}

// A manifest may add protected names, but it cannot grant permission or
// provide a path to open. Look up only fixed markers along the target path.
async function sourceGuard(
  parents: readonly Directory[], relative: string, signal?: AbortSignal,
): Promise<() => void> {
  const parts = relative.split("/");
  const markers = parents.flatMap((dir, index) => {
    const part = parts[index]!.toLowerCase();
    if (part === "generated-project") return [{ path: path.join(dir.path, "generation-manifest.json"),
      key: "protectedFiles", relative: parts.slice(index + 1).join("/") }];
    if (part === "src" || part === "tests") return [{ path: path.join(dir.path, ".qbg-manifest.json"),
      key: "generated", relative: parts.slice(index).join("/") }];
    return [];
  }).map(marker => ({ ...marker, stat: fs.lstatSync(marker.path, { bigint: true, throwIfNoEntry: false }) }));
  if (markers.some(marker => marker.key === "protectedFiles" && !marker.stat)) unsafe();
  const present = markers.filter(marker => marker.stat);
  if (present.length) {
    await rejectNativeReparsePoints([...parents.map(dir => dir.path), ...present.map(marker => marker.path)], signal);
    verifyDirectories(parents);
    for (const marker of present) {
      const stat = regularFile(marker.path);
      same(marker.stat!, stat);
      let names: unknown;
      try {
        const text = new TextDecoder("utf-8", { fatal: true }).decode(readBytes(marker.path, stat));
        const manifest = JSON.parse(text);
        if (marker.key === "protectedFiles" && !isQtManifest(manifest)) unsafe();
        names = manifest[marker.key];
      } catch { unsafe(); }
      if (!names || typeof names !== "object" || Array.isArray(names) ||
          Object.keys(names).some(key => key.toLowerCase() === marker.relative.toLowerCase())) unsafe();
    }
  }
  return () => {
    for (const marker of markers) {
      const now = fs.lstatSync(marker.path, { bigint: true, throwIfNoEntry: false });
      if (marker.stat && now) same(marker.stat, now);
      else if (marker.stat || now) staleFile();
    }
  };
}

// The qbg store also protects nested blueprints beneath a generated
// src/contracts snapshot, even if the generator's manifest has disappeared.
async function blueprintGuard(parents: readonly Directory[], signal?: AbortSignal) {
  let directories = parents.slice(0, -1);
  const pinned: Directory[] = [];
  for (const name of ["src", "contracts"]) {
    const next: Directory[] = [];
    for (const dir of directories) {
      const child = path.join(dir.path, name);
      const info = fs.lstatSync(child, { bigint: true, throwIfNoEntry: false });
      if (!info) continue;
      if (info.isSymbolicLink()) unsafe();
      if (info.isDirectory()) next.push(directory(child));
    }
    if (next.length) {
      await rejectNativeReparsePoints(next.map(dir => dir.path), signal);
      pinned.push(...next);
      verifyDirectories(parents);
      verifyDirectories(pinned);
    }
    directories = next;
  }
  return (owned?: string) => {
    verifyDirectories(pinned);
    for (const dir of directories) {
      if (["blueprint.json", "source-blueprint.json"].every(name =>
        fs.lstatSync(path.join(dir.path, name), { throwIfNoEntry: false }))) unsafe();
    }
    checkStore(parents, owned);
  };
}

export async function writeGuard(
  parents: readonly Directory[], workspaceIndex: number, before: WorkspaceFile,
  blueprint: boolean, signal?: AbortSignal,
) {
  checkCancelled(signal);
  verifyDirectories(parents);
  const destination = path.join(parents.at(-1)!.path, path.posix.basename(before.path));
  const original = regularFile(destination);
  if (!(original.mode & 0o222n)) unsafe();
  const scope = parents.slice(workspaceIndex);
  const protect = blueprint ? await blueprintGuard(scope, signal) : await sourceGuard(scope, before.path, signal);
  return (owned?: string) => {
    checkCancelled(signal);
    verifyDirectories(parents);
    protect(owned);
    compareSnapshot(before, readSnapshot(before.path, parents, original));
  };
}

export async function replaceFile(
  parents: readonly Directory[], workspaceIndex: number, before: WorkspaceFile, text: string,
  blueprint: boolean, signal?: AbortSignal,
): Promise<WorkspaceFile> {
  const folder = parents.at(-1)!.path;
  const destination = path.join(folder, path.posix.basename(before.path));
  const temporary = path.join(folder, ".agent-" + randomUUID() + ".tmp");
  const bytes = Buffer.from(text, "utf8");
  const dirs = parents.map(dir => dir.path);
  let check = await writeGuard(parents, workspaceIndex, before, blueprint, signal);
  check();
  const original = regularFile(destination);
  let stagedId: string | undefined;
  let committed = false;
  try {
    const fd = fs.openSync(temporary, "wx", 0o600);
    try {
      stagedId = id(fs.fstatSync(fd, { bigint: true }));
      fs.writeFileSync(fd, bytes);
      if (process.platform !== "win32") fs.fchmodSync(fd, Number(original.mode & 0o777n));
      fs.fsyncSync(fd);
    } finally {
      fs.closeSync(fd);
    }
    await rejectNativeReparsePoints([...dirs, destination, temporary], signal);
    verifyDirectories(parents);
    // A whole generated tree may have appeared since preview, including
    // previously absent src/contracts directories. Discover it again now.
    if (blueprint) check = await writeGuard(parents, workspaceIndex, before, true, signal);
    const staged = regularFile(temporary);
    if (id(staged) !== stagedId || !bytes.equals(readBytes(temporary, staged))) staleFile();
    // No JS event-loop gap between the final baseline check and publication.
    // As in qbg, path APIs cannot exclude a hostile OS-level rename race.
    check(path.basename(temporary));
    fs.renameSync(temporary, destination);
    committed = true;
    const after = readSnapshot(before.path, parents, regularFile(destination));
    if (after.text !== text) staleFile();
    return after;
  } catch (error) {
    if (committed)
      throw new AgentError("WRITE_UNVERIFIED", "The file was replaced but could not be verified. Inspect it before retrying.");
    if (stagedId) {
      try {
        await rejectNativeReparsePoints([...dirs, temporary]);
        verifyDirectories(parents);
        if (id(regularFile(temporary)) !== stagedId) unsafe();
        fs.unlinkSync(temporary);
      } catch {
        throw new AgentError("CLEANUP_UNSAFE", "Staging file could not be safely removed. Inspect the workspace.");
      }
    }
    throw error;
  }
}
