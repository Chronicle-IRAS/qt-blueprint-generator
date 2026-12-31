import { constants, type BigIntStats } from "node:fs";
import { lstat, mkdir, open, rename, unlink } from "node:fs/promises";
import path from "node:path";
import { AgentError } from "../contracts.ts";
import { checkCancelled, localPathChain, rejectNativeReparsePoints } from "../workspace/index.ts";
import { digest, invalid, MAX_BYTES, validateId } from "./record.ts";

function unsafe(): never {
  throw new AgentError("SESSION_UNSAFE", "Sessions require a private local directory outside the project.");
}

export function conflict(): never {
  throw new AgentError("SESSION_CONFLICT", "The session changed or another save is pending. Resume it again.");
}

export function missing(): never {
  throw new AgentError("SESSION_NOT_FOUND", "The requested session does not exist.");
}

function identity(stat: BigIntStats): string {
  return [stat.dev, stat.ino, stat.birthtimeNs].join(":");
}

async function statIfPresent(file: string) {
  try { return await lstat(file, { bigint: true }); }
  catch (error) { if ((error as NodeJS.ErrnoException).code !== "ENOENT") throw error; }
}

function owned(stat: BigIntStats, mask: bigint) {
  if (process.getuid && (stat.uid !== BigInt(process.getuid()) || (stat.mode & mask))) unsafe();
}

async function ordinary(paths: string[], signal?: AbortSignal) {
  try { await rejectNativeReparsePoints(paths, signal); }
  catch { checkCancelled(signal); unsafe(); }
  checkCancelled(signal);
}

function contains(parent: string, child: string): boolean {
  const rel = path.relative(parent, child);
  return !path.isAbsolute(rel) && rel !== ".." && !rel.startsWith(".." + path.sep);
}

interface Location {
  chain: string[];
  ancestors: string[];
  file: string;
}

export async function locate(directory: string, root: string, id: string, create: boolean, signal?: AbortSignal): Promise<Location> {
  checkCancelled(signal);
  validateId(id);
  let chain: string[];
  try { chain = localPathChain(directory); } catch { unsafe(); }
  if (chain.length < 2 || contains(root, directory) || contains(directory, root)) unsafe();
  const ancestors: string[] = [];
  for (const current of chain) {
    checkCancelled(signal);
    let stat = await statIfPresent(current);
    if (!stat) {
      if (!create) missing();
      // Check existing parents before creating even the first new directory.
      await ordinary(chain.slice(0, ancestors.length), signal);
      try { await mkdir(current, { mode: 0o700 }); }
      catch (error) { if ((error as NodeJS.ErrnoException).code !== "EEXIST") throw error; }
      stat = await lstat(current, { bigint: true });
    }
    if (!stat.isDirectory() || stat.isSymbolicLink()) unsafe();
    if (ancestors.length === chain.length - 1) owned(stat, 0o022n);
    ancestors.push(identity(stat));
    await ordinary([current], signal);
    if (await statIfPresent(path.join(current, ".git")) ||
        await statIfPresent(path.join(current, "generation-manifest.json")) ||
        await statIfPresent(path.join(current, ".qbg-manifest.json")) ||
        await statIfPresent(path.join(current, "blueprint.json"))) unsafe();
    const blueprint = path.join(current, "blueprint");
    const child = await statIfPresent(blueprint);
    if (child?.isSymbolicLink()) unsafe();
    if (child?.isDirectory()) {
      await ordinary([blueprint], signal);
      if (await statIfPresent(path.join(blueprint, "blueprint.json"))) unsafe();
    }
  }
  await ordinary(chain, signal);
  return { chain, ancestors, file: path.join(directory, id + ".json") };
}

async function verify(location: Location, file: string, expected?: string, signal?: AbortSignal) {
  checkCancelled(signal);
  for (const [index, current] of location.chain.entries()) {
    const stat = await lstat(current, { bigint: true });
    if (!stat.isDirectory() || identity(stat) !== location.ancestors[index]) unsafe();
  }
  const stat = await statIfPresent(file);
  if (stat) {
    if (!stat.isFile() || stat.nlink !== 1n || (expected && identity(stat) !== expected)) unsafe();
    owned(stat, 0o077n);
  }
  await ordinary(stat ? [...location.chain, file] : location.chain, signal);
  return stat;
}

export async function load(location: Location, signal?: AbortSignal): Promise<string | undefined> {
  const stat = await verify(location, location.file, undefined, signal);
  if (!stat) return;
  if (stat.size < 1n || stat.size > BigInt(MAX_BYTES)) invalid();
  const handle = await open(location.file, constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK);
  try {
    const opened = await handle.stat({ bigint: true });
    if (identity(opened) !== identity(stat) || opened.nlink !== 1n) unsafe();
    const buffer = Buffer.alloc(Number(stat.size));
    const { bytesRead } = await handle.read(buffer);
    const after = await handle.stat({ bigint: true });
    checkCancelled(signal);
    if (bytesRead !== buffer.length || after.size !== stat.size || after.ctimeNs !== stat.ctimeNs) conflict();
    try { return new TextDecoder("utf-8", { fatal: true, ignoreBOM: true }).decode(buffer); }
    catch { invalid(); }
  } finally { await handle.close(); }
}

export async function assertCheckpoint(location: Location, previous: string, signal?: AbortSignal) {
  const raw = await load(location, signal);
  if (!raw || digest(raw) !== previous || await statIfPresent(location.file + ".next")) conflict();
  checkCancelled(signal);
}

interface CommitOptions {
  previous?: string;
  signal?: AbortSignal;
  beforePublish?: () => Promise<unknown>;
}

// The exclusive staging file is also the inter-process write lock. Rename
// publishes one complete record and releases the lock in the same operation.
export async function commit(location: Location, body: string, options: CommitOptions = {}): Promise<void> {
  const { previous, signal, beforePublish } = options;
  checkCancelled(signal);
  if (Buffer.byteLength(body) > MAX_BYTES) invalid();
  const staging = location.file + ".next";
  const handle = await open(staging, "wx", 0o600).catch(error => {
    if (error.code === "EEXIST") conflict();
    throw error;
  });
  let owner: string | undefined;
  let committed = false;
  try {
    owner = identity(await handle.stat({ bigint: true }));
    if (!await verify(location, staging, owner, signal)) conflict();
    await handle.writeFile(body);
    await handle.sync();
    await handle.close();
    const old = await load(location, signal);
    if ((old === undefined ? undefined : digest(old)) !== previous) conflict();
    await beforePublish?.();
    if (!await verify(location, staging, owner, signal)) conflict();
    // After this point a successful rename has committed, even if cancelled.
    checkCancelled(signal);
    await rename(staging, location.file);
    committed = true;
  } finally {
    if (!committed) {
      await handle.close();
      if (owner && await verify(location, staging, owner)) await unlink(staging);
    }
  }
}
