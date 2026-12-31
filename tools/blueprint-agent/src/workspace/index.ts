import fs from "node:fs";
import path from "node:path";
import { AgentError } from "../contracts.ts";
import {
  compareSnapshot, describe, digest, directory, guarded, readSnapshot, regularFile, replaceFile,
  staleFile, staleWorkspace, verifyDirectories, writeGuard, type Directory, type WorkspaceEntry, type WorkspaceFile,
} from "./files.ts";
import { nativeExclusions, rejectNativeReparsePoints } from "./native.ts";
import {
  assertEditablePath, checkCancelled, checkDirectory, checkFileName, checkText, localPathChain,
  MAX_COMPONENTS, MAX_ENTRIES, MAX_FILES, MAX_FILE_BYTES, relativeParts, unsafe,
} from "./policy.ts";

export { assertEditablePath, checkCancelled, checkText, localPathChain, MAX_FILE_BYTES, MAX_FILES };
export { rejectNativeReparsePoints };
export { isQtManifest, type QtManifest } from "./manifest.ts";
export type { WorkspaceEntry, WorkspaceFile };

interface Branch {
  relative: string;
  parents: readonly Directory[];
}

function limit(): never {
  throw new AgentError("WORKSPACE_LIMIT", "Workspace enumeration exceeded the file, entry, or depth limit.");
}

function allowed(name: string, folder: boolean): boolean {
  try {
    if (folder) checkDirectory(name);
    else checkFileName(name);
    return true;
  } catch (error) {
    if (error instanceof AgentError) return false;
    throw error;
  }
}

/** A capability bound to the host-authorized local root, never to a model argument. */
export class Workspace {
  readonly root: string;
  readonly identity: string;
  readonly #ancestors: readonly Directory[];
  readonly #canonicalRoot: string;
  readonly #snapshots = new WeakSet<WorkspaceFile>();

  private constructor(ancestors: Directory[], canonical: string) {
    this.#ancestors = ancestors;
    this.#canonicalRoot = canonical;
    this.root = ancestors.at(-1)!.path;
    this.identity = digest(JSON.stringify([canonical, ...ancestors.map(dir => dir.id)]));
    Object.freeze(this);
  }

  static async open(root: string, signal?: AbortSignal): Promise<Workspace> {
    return guarded(async () => {
      checkCancelled(signal);
      const chain = localPathChain(root);
      if (chain.length < 2 || chain.some(file => /^\.(?:git|ssh|aws|gnupg|blueprint-agent)$/i.test(path.basename(file)))) unsafe();
      const ancestors = chain.map(directory);
      await rejectNativeReparsePoints(chain, signal);
      checkCancelled(signal);
      verifyDirectories(ancestors);
      return new Workspace(ancestors, fs.realpathSync.native(ancestors.at(-1)!.path));
    });
  }

  async assertRoot(signal?: AbortSignal): Promise<void> {
    return guarded(async () => {
      checkCancelled(signal);
      verifyDirectories(this.#ancestors);
      await rejectNativeReparsePoints(this.#ancestors.map(dir => dir.path), signal);
      checkCancelled(signal);
      verifyDirectories(this.#ancestors);
      const current = fs.realpathSync.native(this.root);
      if (current !== this.#canonicalRoot) staleWorkspace();
    });
  }

  async list(signal?: AbortSignal): Promise<string[]> {
    return (await this.inventory(signal)).map(entry => entry.path);
  }

  async inventory(signal?: AbortSignal): Promise<WorkspaceEntry[]> {
    return guarded(async () => {
      await this.assertRoot(signal);
      const result: WorkspaceEntry[] = [];
      let level: Branch[] = [{ relative: "", parents: this.#ancestors }];
      let visited = 0;
      while (level.length) {
        // Check one whole level with the native probe before descending into
        // any of its children. Do not allocate an unbounded readdir result.
        const children: { relative: string; parents: readonly Directory[]; absolute: string; stat: fs.BigIntStats }[] = [];
        for (const { relative, parents } of level) {
          checkCancelled(signal);
          verifyDirectories(parents);
          const folder = parents.at(-1)!.path;
          for await (const entry of await fs.promises.opendir(folder)) {
            checkCancelled(signal);
            if (++visited > MAX_ENTRIES) limit();
            if ((!entry.isDirectory() && !entry.isFile()) || !allowed(entry.name, entry.isDirectory())) continue;
            const child = relative ? relative + "/" + entry.name : entry.name;
            if (child.length > 2048 || child.split("/").length > MAX_COMPONENTS) limit();
            const absolute = path.join(folder, entry.name);
            const stat = fs.lstatSync(absolute, { bigint: true });
            if (stat.isSymbolicLink() || (stat.isFile() && (stat.nlink !== 1n || stat.size > MAX_FILE_BYTES))) continue;
            if (!stat.isDirectory() && !stat.isFile()) continue;
            if (stat.isDirectory() !== entry.isDirectory()) staleWorkspace();
            children.push({ relative: child, parents, absolute, stat });
          }
          verifyDirectories(parents);
        }
        const blocked = await nativeExclusions(children.map(item => item.absolute), signal);
        for (const branch of level) verifyDirectories(branch.parents);
        level = [];
        for (const { relative, parents, absolute, stat } of children) {
          checkCancelled(signal);
          if (blocked.has(absolute)) continue;
          const now = fs.lstatSync(absolute, { bigint: true });
          if (now.dev !== stat.dev || now.ino !== stat.ino || now.birthtimeNs !== stat.birthtimeNs) staleWorkspace();
          if (stat.isDirectory()) {
            level.push({ relative, parents: [...parents, directory(absolute)] });
          } else {
            if (!now.isFile() || now.nlink !== 1n || now.size > MAX_FILE_BYTES) continue;
            if (result.length >= MAX_FILES) limit();
            result.push(describe(relative, parents, now));
          }
        }
      }
      await this.assertRoot(signal);
      return result.sort((a, b) => a.path < b.path ? -1 : a.path > b.path ? 1 : 0);
    });
  }

  async #location(relative: string, signal?: AbortSignal) {
    checkCancelled(signal);
    const parts = relativeParts(relative);
    verifyDirectories(this.#ancestors);
    const parents = [...this.#ancestors];
    for (const part of parts.slice(0, -1)) parents.push(directory(path.join(parents.at(-1)!.path, part)));
    const file = path.join(parents.at(-1)!.path, parts.at(-1)!);
    const stat = regularFile(file);
    await rejectNativeReparsePoints([...parents.map(dir => dir.path), file], signal);
    checkCancelled(signal);
    verifyDirectories(parents);
    return { parents, stat };
  }

  async read(relative: string, signal?: AbortSignal): Promise<WorkspaceFile> {
    return guarded(async () => {
      const { parents, stat } = await this.#location(relative, signal);
      const snapshot = readSnapshot(relative, parents, stat);
      this.#snapshots.add(snapshot);
      return snapshot;
    });
  }

  async #current(file: WorkspaceFile, signal?: AbortSignal) {
    checkCancelled(signal);
    if (!this.#snapshots.has(file)) staleFile();
    try {
      const { parents, stat } = await this.#location(file.path, signal);
      compareSnapshot(file, readSnapshot(file.path, parents, stat));
      return parents;
    } catch (error) {
      if (error instanceof AgentError && ["CANCELLED", "STALE_WORKSPACE", "PATH_UNSAFE"].includes(error.code))
        throw error;
      staleFile();
    }
  }

  async assertCurrent(file: WorkspaceFile, signal?: AbortSignal): Promise<void> {
    await this.#current(file, signal);
  }

  async assertEditable(
    file: WorkspaceFile, signal?: AbortSignal, kind: "source" | "blueprint" = "source",
  ): Promise<void> {
    return guarded(async () => {
      checkCancelled(signal);
      if (!this.#snapshots.has(file)) staleFile();
      assertEditablePath(file.path, kind, this.#canonicalRoot);
      const parents = await this.#current(file, signal);
      const check = await writeGuard(parents, this.#ancestors.length - 1, file, kind === "blueprint", signal);
      check();
    });
  }

  async applyApproved(
    file: WorkspaceFile, text: string, approved: boolean, signal?: AbortSignal,
    kind: "source" | "blueprint" = "source",
  ): Promise<WorkspaceFile> {
    return guarded(async () => {
      checkCancelled(signal);
      if (approved !== true) throw new AgentError("APPROVAL_REQUIRED", "Explicit approval is required.");
      if (!this.#snapshots.has(file)) staleFile();
      assertEditablePath(file.path, kind, this.#canonicalRoot);
      checkText(text);
      const parents = await this.#current(file, signal);
      const result = await replaceFile(parents, this.#ancestors.length - 1, file, text, kind === "blueprint", signal);
      this.#snapshots.add(result);
      return result;
    });
  }
}
