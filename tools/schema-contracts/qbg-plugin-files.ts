import fs from "node:fs";
import path from "node:path";
import { BlueprintPathError, fileIdentity, localPathChain, rejectNativeReparsePoints } from "./blueprint-store-paths.js";
import { localPath, QbgError } from "./qbg-core.js";
import { checkProjectParent } from "./qbg-project.js";

const stageName = ".qbg-stage";
const scaffoldFiles = ["README.md", "tests.json", "plugin.json"];
const stat = (file: string) => fs.lstatSync(file, { bigint: true, throwIfNoEntry: false });
const conflict = (message: string) => new QbgError(6, "OUTPUT_CONFLICT", message);
const unsafe = (message: string) => new QbgError(6, "PATH_UNSAFE", message);

function directoryName(input: string): string {
  if (input.split(/[\\/]/).includes("..")) throw unsafe("Parent traversal is not allowed in a plugin path.");
  let dir: string;
  try { dir = localPath(input); }
  catch { throw unsafe("Use an unambiguous local plugin directory."); }
  if (dir.split(path.sep).some(part => [".git", stageName].includes(part.toLowerCase())))
    throw unsafe("Choose a directory outside Git metadata and recovery paths.");
  return dir;
}

function directoryId(dir: string): string {
  const info = stat(dir);
  if (!info) throw new QbgError(3, "DIRECTORY_MISSING", "Directory does not exist: " + dir);
  if (!info.isDirectory() || info.isSymbolicLink()) throw unsafe("Expected a directory without links: " + dir);
  return fileIdentity(info);
}

// Recheck the identity of each component after asynchronous checks and before
// removing anything. A replacement directory never inherits ownership.
class Location {
  private readonly ids = new Map<string, string>();

  constructor(dir: string) {
    for (const part of localPathChain(dir)) this.ids.set(part, directoryId(part));
  }

  check() {
    for (const [part, id] of this.ids)
      if (directoryId(part) !== id) throw conflict("Directory changed: " + part);
  }

  async verify(files: string[] = []) {
    this.check();
    try { await rejectNativeReparsePoints([...this.ids.keys(), ...files]); }
    catch (e) {
      if (e instanceof BlueprintPathError) throw unsafe(e.message);
      throw e;
    }
    this.check();
  }

  create(dir: string) {
    this.check();
    fs.mkdirSync(dir, { mode: 0o700 });
    this.ids.set(dir, directoryId(dir));
  }

  remove(dir: string) {
    this.check();
    fs.rmdirSync(dir);
    this.ids.delete(dir);
  }
}

export async function pluginDirectory(input: string): Promise<string> {
  const dir = directoryName(input);
  await new Location(dir).verify();
  return dir;
}

interface Entry {
  name: string;
  temp: string;
  file: string;
  id?: string;
  stamp?: { size: bigint; modified: bigint };
  published?: boolean;
}

function checkFile(file: string, entry: Entry, links: bigint) {
  const info = stat(file);
  if (!info?.isFile() || info.nlink !== links || fileIdentity(info) !== entry.id ||
      (entry.stamp && (entry.stamp.modified !== info.mtimeNs || entry.stamp.size !== info.size)))
    throw conflict("Plugin output changed during publication: " + file);
}

export async function publishPluginFiles(
  directory: string, files: Readonly<Record<string, string | Uint8Array>>, dryRun: boolean,
  mode: "create" | "pack" = "create",
): Promise<void> {
  const dir = directoryName(directory);
  const names = Object.keys(files);
  if (mode === "create"
    ? names.length !== scaffoldFiles.length || !scaffoldFiles.every(name => names.includes(name))
    : mode !== "pack" || names.length !== 1 || !/^[a-z0-9][a-z0-9._-]*\.tar\.gz$/i.test(names[0]))
    throw unsafe("Expected the three scaffold files or one portable .tar.gz archive name.");

  const stage = path.join(dir, stageName);
  // Publish the descriptor last. An interrupted create cannot present a
  // readable descriptor while its examples or documentation are missing.
  const entries: Entry[] = (mode === "create" ? scaffoldFiles : names).map(name => ({
    name, temp: path.join(stage, name), file: directoryName(path.join(dir, name)),
  }));
  const location = new Location(path.dirname(dir));
  const existing = !!stat(dir);
  const base = existing ? new Location(dir) : location;
  const available = (staging: boolean) => {
    const current = fs.readdirSync(dir).filter(name => !staging || name !== stageName);
    if (current.some(name => name.toLowerCase() === stageName))
      throw conflict("Inspect an existing or interrupted transaction in " + stage + " before retrying.");
    if (mode === "create" && current.length)
      throw conflict("Choose an empty or new directory for the plugin: " + dir);
    if (current.some(name => name.toLowerCase() === names[0].toLowerCase()))
      throw conflict("The archive already exists. Choose a separate output directory: " + entries[0].file);
  };
  await base.verify();
  await checkProjectParent(existing ? dir : path.dirname(dir), true, false);
  base.check();
  if (existing) available(false);
  else if (stat(dir)) throw conflict("Another writer created " + dir);
  if (dryRun) return;

  let created = false, staging = false, committed = false;
  try {
    if (!existing) { base.create(dir); created = true; }
    base.create(stage);
    staging = true;
    for (const entry of entries) {
      base.check();
      const fd = fs.openSync(entry.temp, "wx", 0o600);
      try {
        entry.id = fileIdentity(fs.fstatSync(fd, { bigint: true }));
        fs.writeFileSync(fd, files[entry.name]);
        fs.fsyncSync(fd);
        const info = fs.fstatSync(fd, { bigint: true });
        if (info.size !== BigInt(Buffer.byteLength(files[entry.name])))
          throw new QbgError(3, "OUTPUT_FAILED", "Incomplete staging write for " + entry.name);
        entry.stamp = { size: info.size, modified: info.mtimeNs };
      } finally { fs.closeSync(fd); }
    }
    await base.verify(entries.map(entry => entry.temp));
    available(true);
    for (const entry of entries) {
      base.check();
      checkFile(entry.temp, entry, 1n);
      // Never fall back to a non-exclusive copy on volumes without hard links.
      try { fs.linkSync(entry.temp, entry.file); }
      catch (error) {
        const code = (error as NodeJS.ErrnoException).code;
        if (code === "ENOTSUP" || code === "EOPNOTSUPP")
          throw new QbgError(3, "OUTPUT_FAILED", "Choose a local volume that supports hard links to publish the plugin safely.");
        throw error;
      }
      entry.published = true;
    }
    await base.verify(entries.flatMap(entry => [entry.temp, entry.file]));
    if (mode === "create" && fs.readdirSync(dir).some(name => name !== stageName && !names.includes(name)))
      throw conflict("Another writer added a file in " + dir);
    for (const entry of entries) {
      checkFile(entry.temp, entry, 2n);
      checkFile(entry.file, entry, 2n);
    }
    committed = true;
  } catch (e) {
    if (e instanceof QbgError) throw e;
    if ((e as NodeJS.ErrnoException).code === "EEXIST") throw conflict("Plugin output already exists in " + dir);
    throw new QbgError(3, "OUTPUT_FAILED", "Cannot publish the plugin files. Check permissions and disk space.");
  } finally {
    let retained = false;
    for (const entry of committed ? entries : entries.reverse()) {
      if (!entry.id) continue;
      try {
        base.check();
        checkFile(entry.temp, entry, entry.published ? 2n : 1n);
        if (entry.published) {
          checkFile(entry.file, entry, 2n);
          if (!committed) fs.unlinkSync(entry.file);
        }
        fs.unlinkSync(entry.temp);
      } catch { retained = true; }
    }
    if (staging) {
      try { base.remove(stage); }
      catch { retained = true; }
    }
    if (created && !committed && !retained) {
      try { base.remove(dir); }
      catch { /* A concurrent writer's files must survive rollback. */ }
    }
    if (retained) throw new QbgError(6, "OUTPUT_RECOVERY_REQUIRED",
      "Inspect the retained plugin output and staging files before retrying: " + stage,
      [], { directory: dir, stage, committed });
  }
}
