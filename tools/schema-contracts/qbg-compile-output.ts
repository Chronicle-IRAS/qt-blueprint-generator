import { createHash } from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { BlueprintPathError, blueprintDirectory, fileIdentity, rejectNativeReparsePoints } from "./blueprint-store-paths.js";
import { indexJsonValueSpans } from "./json-value-spans.js";
import { QbgError, readText, type Source } from "./qbg-core.js";
import { checkProjectParent } from "./qbg-project.js";
import type { Artifact } from "./qbg-codegen.js";

const manifest = ".qbg-manifest.json";
const stageName = ".qbg-stage";
const fileLimit = 32 * 1024 * 1024;
const digest = (data: string | Buffer) => createHash("sha256").update(data).digest("hex");
const stat = (name: string) => fs.lstatSync(name, { bigint: true, throwIfNoEntry: false });
const conflict = (message: string) => new QbgError(6, "OUTPUT_CONFLICT", message);

function local(name: string) {
  try { return blueprintDirectory(name); }
  catch { throw conflict("Unsafe output path: " + name); }
}

// Remember missing directories too. Only this transaction can turn them into
// ordinary directories. Never recursively delete a tree, even on failure.
class Directories {
  private readonly pinned = new Map<string, string | undefined>();
  readonly created: string[] = [];

  // A generated subdirectory may itself contain an unrelated blueprint.
  // Check only touched directories, once per phase, without following links.
  screen(output: string) {
    for (const [dir, id] of this.pinned) {
      if (!id || (dir !== output && !dir.startsWith(output + path.sep))) continue;
      this.check(dir);
      const names = new Set(fs.readdirSync(dir).map(name => name.toLowerCase()));
      const project = ["blueprint", "project"].some(folder =>
        names.has(folder) && stat(path.join(dir, folder))?.isDirectory() &&
        stat(path.join(dir, folder, "blueprint.json")));
      if (project || names.has("blueprint.json") || names.has("generation-manifest.json") ||
          names.has(".qtblueprint-offline-example.json") || (names.has("cmakecache.txt") && names.has("cmakefiles")))
        throw conflict("Refusing to generate into an existing project or build: " + dir);
    }
  }

  check(dir: string, create = false): string {
    const up = path.dirname(dir);
    const parent = up === dir ? dir : this.check(up, create);
    const info = stat(dir);
    const id = info && fileIdentity(info);
    if ((info && !info.isDirectory()) || path.basename(dir).toLowerCase() === ".git" ||
        (this.pinned.has(dir) && id !== this.pinned.get(dir))) {
      throw conflict("Unsafe or changed output directory: " + dir);
    }
    this.pinned.set(dir, id);
    if (info) return dir;
    if (!create) return parent;
    fs.mkdirSync(dir);
    const created = stat(dir);
    if (!created?.isDirectory()) throw conflict("Output directory changed during creation: " + dir);
    this.pinned.set(dir, fileIdentity(created));
    this.created.push(dir);
    return dir;
  }

  existing(): string[] {
    return [...this.pinned].filter(([, id]) => id).map(([dir]) => dir);
  }
}

async function rejectNative(dirs: Directories, files: readonly string[]) {
  const paths = new Set(dirs.existing());
  for (const file of files) if (stat(file)) paths.add(file);
  try { await rejectNativeReparsePoints([...paths]); }
  catch (error) {
    if (error instanceof BlueprintPathError) throw new QbgError(6, "PATH_UNSAFE", error.message);
    throw error;
  }
}

interface Stamp { id: string; hash: string }
// Never read a user's implementation merely to decide whether to keep it.
function protectedId(file: string) {
  const info = stat(file);
  if (!info) return undefined;
  if (!info.isFile() || info.nlink !== 1n) throw conflict("Unsafe user source path: " + file);
  return fileIdentity(info);
}

function snapshot(file: string, links = 1n, keep?: (bytes: Buffer) => void): Stamp | undefined {
  const before = stat(file);
  if (!before) return undefined;
  if (!before.isFile() || before.nlink !== links || before.size > fileLimit)
    throw conflict("Expected a regular, unlinked output file up to 32 MiB: " + file);
  const fd = fs.openSync(file, fs.constants.O_RDONLY | (fs.constants.O_NOFOLLOW ?? 0) | (fs.constants.O_NONBLOCK ?? 0));
  try {
    const id = fileIdentity(before);
    const opened = fs.fstatSync(fd, { bigint: true });
    if (id !== fileIdentity(opened) || before.size !== opened.size) throw conflict("File replaced: " + file);
    const bytes = fs.readFileSync(fd);
    const after = stat(file);
    if (!after || id !== fileIdentity(after) || after.nlink !== links ||
        after.mtimeNs !== before.mtimeNs || BigInt(bytes.length) !== before.size)
      throw conflict("File changed during read: " + file);
    keep?.(bytes);
    return { id, hash: digest(bytes) };
  } finally { fs.closeSync(fd); }
}

function verify(file: string, expected?: Stamp, links = 1n) {
  const current = snapshot(file, links);
  if (current?.id !== expected?.id || current?.hash !== expected?.hash)
    throw conflict("Output changed since preview: " + file);
}

// A manifest records baselines only. It never supplies a path to create,
// update or remove. In particular, retired modules stay on disk.
function baselines(bytes: Buffer, projectId: string) {
  try {
    const text = new TextDecoder("utf-8", { fatal: true }).decode(bytes);
    indexJsonValueSpans(text);
    const record = JSON.parse(text);
    if (record.version === 1 && record.projectId === projectId && record.generated &&
        Object.keys(record).length === 3 &&
        typeof record.generated === "object" && !Array.isArray(record.generated) &&
        Object.values(record.generated).every(hash => typeof hash === "string" && /^[a-f0-9]{64}$/.test(hash)))
      return new Map<string, string>(Object.entries(record.generated));
  } catch { /* Refuse to replace an unrecognized file. */ }
  throw conflict("Invalid or unrelated " + manifest + ". Choose a separate output directory.");
}

function validate(output: string, files: readonly Artifact[]) {
  const paths = new Set<string>();
  let total = 0;
  for (const file of files) {
    const size = Buffer.byteLength(file.content);
    total += size;
    if (size > fileLimit || total > 2 * fileLimit)
      throw new QbgError(7, "RESOURCE_LIMIT", "Generated files exceed 32 MiB per file or 64 MiB in total");
    const name = file.path.toLowerCase();
    if (!/^[a-z0-9_-][a-z0-9_.-]*(\/[a-z0-9_-][a-z0-9_.-]*)*$/.test(name) || paths.has(name))
      throw conflict("Unsafe or duplicate artifact path: " + file.path);
    local(path.join(output, file.path));
    paths.add(name);
  }
  for (const name of paths) {
    for (let dir = path.posix.dirname(name); dir !== "."; dir = path.posix.dirname(dir))
      if (paths.has(dir)) throw conflict("File and directory collision: " + dir);
  }
}

type Action = "create" | "update" | "unchanged" | "preserve" | "conflict";
interface Job {
  file: string; content: string; before?: Stamp; temp: string; backup: string;
  staged?: Stamp; backedUp?: boolean; published?: boolean;
}

async function publish(dirs: Directories, output: string, jobs: Job[], recheck: () => Promise<void>) {
  // A new, exclusive staging directory also serializes cooperating writers.
  // Publication uses create-only links. The originals remain recoverable
  // until all replacements, including the last manifest, have been verified.
  const stage = path.join(output, stageName);
  let committed = false;
  try {
    dirs.check(stage, true);
    for (const job of jobs) {
      dirs.check(path.dirname(job.file), true);
      dirs.check(stage);
      const fd = fs.openSync(job.temp, "wx", 0o600);
      try {
        job.staged = { id: fileIdentity(fs.fstatSync(fd, { bigint: true })), hash: digest(job.content) };
        fs.writeFileSync(fd, job.content);
        fs.fsyncSync(fd);
      } finally { fs.closeSync(fd); }
    }
    await recheck();
    for (const job of jobs) {
      dirs.check(stage);
      dirs.check(path.dirname(job.file));
      verify(job.temp, job.staged);
      verify(job.file, job.before);
      if (job.before) {
        if (stat(job.backup)) throw conflict("Unexpected backup destination");
        fs.renameSync(job.file, job.backup);
        job.backedUp = true;
        verify(job.backup, job.before);
      }
      fs.linkSync(job.temp, job.file);
      job.published = true;
    }
    await recheck();
    for (const job of jobs) verify(job.file, job.staged, 2n);
    committed = true;
  } finally {
    const recovery: { path: string; backup?: string }[] = [];
    let retainedDirectory = false;
    for (const job of jobs.reverse()) {
      if (!job.staged) continue;
      try {
        dirs.check(stage);
        dirs.check(path.dirname(job.file));
        if (job.published && !committed) {
          verify(job.file, job.staged, 2n);
          fs.unlinkSync(job.file);
        }
        const temp = stat(job.temp);
        if (!temp?.isFile() || fileIdentity(temp) !== job.staged.id ||
            temp.nlink !== (job.published && committed ? 2n : 1n)) throw conflict("Staging file changed");
        fs.unlinkSync(job.temp);
        if (job.backedUp) {
          verify(job.backup, job.before);
          if (!committed) fs.linkSync(job.backup, job.file);
          fs.unlinkSync(job.backup);
        }
      } catch {
        recovery.push({ path: path.relative(output, job.file).split(path.sep).join("/"),
          ...(job.backedUp ? { backup: path.basename(job.backup) } : {}) });
      }
    }
    for (const dir of dirs.created.reverse()) {
      if (committed && dir !== stage) continue;
      try { dirs.check(dir); fs.rmdirSync(dir); }
      catch { retainedDirectory = true; }
    }
    if (recovery.length || retainedDirectory) throw new QbgError(6, "OUTPUT_RECOVERY_REQUIRED",
      (committed ? "Generated files were published. " : "Rollback could not be verified. ") +
      "Inspect the output and retained files in " + stage + " before retrying.",
      [], { output, stage, committed, recovery });
  }
}

export async function writeOutput(
  source: Source, output: string, files: readonly Artifact[], dryRun: boolean,
) {
  const dirs = new Directories();
  output = local(output);
  if (output.split(path.sep).some(part => part.toLowerCase() === stageName))
    throw conflict("Choose an output directory outside the reserved " + stageName + " directory");
  const relative = path.relative(output, source.file);
  if (!relative || (!relative.startsWith(".." + path.sep) && !path.isAbsolute(relative)))
    throw conflict("Choose an output directory separate from the input project");
  validate(output, files);
  const targets = [...files.map(artifact => path.join(output, artifact.path)), path.join(output, manifest)];
  const checkSource = async () => {
    if (digest(await readText(source.file, 6)) !== source.sha256)
      throw conflict("Blueprint changed during compilation. Reload and retry.");
  };
  const stage = path.join(output, stageName);
  const nearest = dirs.check(output);
  await checkProjectParent(nearest, false, false);
  for (const target of targets) dirs.check(path.dirname(target));
  await rejectNative(dirs, targets);
  if (dirs.check(stage) === stage) throw conflict("Output is busy or has an interrupted transaction: " + stage);
  await checkSource();
  dirs.check(output);
  const projectId = JSON.parse(source.sourceText).projectId;
  let previous = new Map<string, string>();
  const baseline = snapshot(path.join(output, manifest), 1n, bytes => { previous = baselines(bytes, projectId); });
  // Keep a retired module's baseline so an undo can restore it without
  // treating its surviving scaffold as either unowned or safe to overwrite.
  const hashes = new Map(previous);
  for (const artifact of files) {
    if (artifact.protected) hashes.delete(artifact.path);
    else hashes.set(artifact.path, digest(artifact.content));
  }
  const generated = Object.fromEntries(hashes);
  const marker = { path: manifest, protected: false, content: JSON.stringify({ version: 1, projectId, generated }, null, 2) + "\n" };
  if (Buffer.byteLength(marker.content) > 8 * 1024 * 1024)
    throw conflict("The generation manifest is too large. Choose a new output directory.");
  const jobs: Job[] = [];
  const unchanged: (() => void)[] = [];
  const plan = [...files, marker].map(artifact => {
    const file = path.join(output, artifact.path);
    dirs.check(path.dirname(file));
    if (artifact.protected) {
      const id = protectedId(file);
      if (id) {
        unchanged.push(() => {
          if (protectedId(file) !== id) throw conflict("Protected source changed: " + file);
        });
        return { path: artifact.path, action: "preserve" as const, protected: true };
      }
    }
    const before = artifact === marker ? baseline : artifact.protected ? undefined : snapshot(file);
    let action: Action;
    if (!before) action = "create";
    else if (artifact !== marker && previous.get(artifact.path) !== before.hash) action = "conflict";
    else action = digest(artifact.content) === before.hash ? "unchanged" : "update";
    if (action === "create" || action === "update") {
      const base = path.join(stage, String(jobs.length));
      jobs.push({ file, content: artifact.content, before, temp: base + ".new", backup: base + ".old" });
    } else if (action === "unchanged") unchanged.push(() => verify(file, before));
    return { path: artifact.path, action, protected: artifact.protected };
  });
  dirs.screen(output);
  const data = { output, dryRun, files: plan };
  const conflicts = plan.filter(f => f.action === "conflict");
  if (conflicts.length) throw new QbgError(6, "OUTPUT_CONFLICT",
    "Generated file was changed or is not owned by qbg: " + conflicts[0].path, [], data);
  if (!dryRun && jobs.length) {
    const recheck = async () => {
      await checkProjectParent(output, false, false);
      await checkSource();
      dirs.screen(output);
      await rejectNative(dirs, targets);
      for (const check of unchanged) check();
    };
    try { await publish(dirs, output, jobs, recheck); }
    catch (error) {
      if (error instanceof QbgError) throw error;
      if ((error as NodeJS.ErrnoException).code === "EEXIST") throw conflict("Output changed during publication");
      throw new QbgError(3, "OUTPUT_FAILED", "Could not publish the generated files. Check disk space and permissions.");
    }
  }
  return { data };
}
