import { randomUUID } from "node:crypto";
import fs from "node:fs/promises";
import path from "node:path";
import { readBlueprintDocument } from "./blueprint-document-reader.js";
import { catalog, createProject } from "./blueprint-project.js";
import {
  BlueprintPathError, fileIdentity, inspectBlueprintDirectory, inspectOwnedTemp, localPathChain,
  rejectNativeReparsePoints, type BlueprintPathSnapshot,
} from "./blueprint-store-paths.js";
import { handleSuggestionRequest } from "./blueprint-suggestions.js";
import { localPath, QbgError, readText, type Context, type Result, type Source } from "./qbg-core.js";
import { QT_WIDGETS_TARGET_ID } from "./qt-target-contract.js";

// Check before making even an empty directory. The preserving store repeats
// its own checks at each stage of the actual blueprint transaction.
export async function checkProjectParent(parent: string, creatingProject = false, native = true): Promise<void> {
  const ancestors = localPathChain(parent);
  for (const dir of ancestors) {
    const info = await fs.lstat(dir);
    if (!info.isDirectory() || info.isSymbolicLink() || path.basename(dir).toLowerCase() === ".git")
      throw new QbgError(6, "PATH_UNSAFE", "Choose a local directory outside links and Git metadata.");
    const names = new Set((await fs.readdir(dir)).map(name => name.toLowerCase()));
    const contains = async (relative: string) => {
      try { await fs.lstat(path.join(dir, relative)); return true; }
      catch (error) {
        if (["ENOENT", "ENOTDIR"].includes((error as NodeJS.ErrnoException).code ?? "")) return false;
        throw error;
      }
    };
    if (names.has("blueprint.json") || names.has("generation-manifest.json") ||
        names.has(".qtblueprint-offline-example.json") ||
        (names.has("cmakecache.txt") && names.has("cmakefiles")) ||
        (names.has("src") && await contains("src/contracts/blueprint.json") && await contains("src/contracts/source-blueprint.json")) ||
        (creatingProject && (names.has(".qbg-manifest.json") ||
          (names.has("blueprint") && await contains("blueprint/blueprint.json")) ||
          (names.has("project") && await contains("project/blueprint.json")))))
      throw new QbgError(6, "DIRECTORY_UNSUITABLE", "Choose a directory outside projects, workspaces and build outputs.");
  }
  if (native) {
    try { await rejectNativeReparsePoints(ancestors); }
    catch (error) {
      if (error instanceof BlueprintPathError)
        throw new QbgError(6, "PATH_UNSAFE", "Choose a local directory outside links and Git metadata.");
      throw error;
    }
  }
}

export async function init(ctx: Context, directory: string, options: { name?: string; target?: string }): Promise<Result> {
  const root = localPath(directory);
  if (root.split(path.sep).some(part => [".git", ".qbg-stage"].includes(part.toLowerCase())))
    throw new QbgError(6, "PATH_UNSAFE", "Choose a directory outside Git metadata and recovery paths.");
  const projectName = (options.name ?? path.basename(root)).trim();
  if (!projectName) throw new QbgError(2, "PROJECT_NAME_REQUIRED", "Use a non-empty project name.");
  const targets = catalog(ctx.registry).targets;
  const targetId = options.target ?? (targets.length === 1 ? targets[0].targetId : QT_WIDGETS_TARGET_ID);
  if (!targets.some(target => target.targetId === targetId))
    throw new QbgError(2, "TARGET_UNAVAILABLE", "Use --target with a target ID from qbg plugins describe.");
  const stem = projectName.toLowerCase().split(/[^a-z0-9]+/).filter(Boolean).join("-").slice(0, 32);
  const projectId = (stem || "project") + "-" + randomUUID().replaceAll("-", "").slice(0, 12);

  // Keep the same layout as the desktop project picker. Only blueprint.json
  // may live in the preserving store. Trust comes from the selected registry,
  // never from an existing blueprint or a file found in the target directory.
  const project = path.join(root, "blueprint");
  const file = path.join(project, "blueprint.json");
  const trust = path.join(root, "trust.json");
  const snapshot = ctx.registry.snapshot();
  const declarations = JSON.stringify({
    descriptors: snapshot.plugins.map(entry => entry.descriptor), trustedLocks: snapshot.context.pluginLocks,
  });
  const created = new Map<string, string>();
  const mkdir = async (dir: string) => {
    try { await fs.mkdir(dir, { mode: 0o700 }); }
    catch (e) {
      if ((e as NodeJS.ErrnoException).code !== "EEXIST") throw e;
      if (dir === root) return; // inspectBlueprintDirectory verifies emptiness and ancestors below.
      throw new QbgError(6, "CONFLICT", "Another writer created the blueprint directory.");
    }
    created.set(dir, fileIdentity(await fs.lstat(dir, { bigint: true })));
  };

  let location: BlueprintPathSnapshot | undefined;
  let trustId: string | undefined;
  let published = false;
  try {
    await checkProjectParent(path.dirname(root), true);
    if (path.basename(root).toLowerCase() === ".git")
      throw new QbgError(6, "PATH_UNSAFE", "Choose a directory outside Git metadata.");
    await mkdir(root);
    location = await inspectBlueprintDirectory(root, "empty");
    const handle = await fs.open(trust, "wx", 0o600);
    try {
      trustId = fileIdentity(await handle.stat({ bigint: true }));
      await handle.writeFile(declarations);
      await handle.sync();
    } finally { await handle.close(); }
    await inspectOwnedTemp(location, trust, trustId, 1n);
    await mkdir(project);
    if (snapshot !== ctx.registry.snapshot())
      throw new QbgError(6, "REGISTRY_CHANGED", "Trust changed during initialization.");
    const result = await createProject(project, projectId, projectName, targetId, ctx.registry);
    if (result.status === "failed") {
      published = result.writeState === "committed-unverified";
      throw new QbgError(result.code === "IO_ERROR" ? 3 : 6, result.code, result.message, result.diagnostics,
        { file, trust, writeState: result.writeState, retainedTempPath: result.retainedTempPath });
    }
    published = true;
    try {
      await inspectOwnedTemp(location, trust, trustId, 1n);
      if (await readText(trust, 3) !== declarations) throw new Error("Trust changed");
    } catch {
      throw new QbgError(6, "TRUST_CHANGED", "The blueprint was created but trust verification failed. Check both files before use.",
        [], { file, trust, writeState: "committed-unverified" });
    }
    return { data: { directory: root, file, trust, projectId, projectName, targetId, sha256: result.sha256, writeState: "verified" } };
  } catch (error) {
    if (error instanceof BlueprintPathError) throw new QbgError(6, error.code, error.message);
    if ((error as NodeJS.ErrnoException).code === "EEXIST")
      throw new QbgError(6, "CONFLICT", "Another writer created the trust file.");
    throw error;
  } finally {
    // Never undo a committed store operation. On earlier failures, a concurrent
    // writer's entry, a moved directory or an edited trust file must survive.
    if (!published) {
      if (location && trustId) {
        try {
          await inspectOwnedTemp(location, trust, trustId, 1n);
          if (await readText(trust, 3) === declarations) await fs.unlink(trust);
        } catch { /* Preserve files whose ownership can no longer be established. */ }
      }
      for (const [dir, id] of [...created].reverse()) {
        try {
          await checkProjectParent(path.dirname(dir));
          const stat = await fs.lstat(dir, { bigint: true });
          if (stat.isDirectory() && fileIdentity(stat) === id) await fs.rmdir(dir);
        } catch { /* A directory may now contain someone else's files. */ }
      }
    }
  }
}

export async function suggest(ctx: Context, source: Source, prompt: string, mode?: string): Promise<Result> {
  if (!prompt.trim() || prompt.length > 4096)
    throw new QbgError(2, "INVALID_PROMPT", "Provide a --prompt of 1 to 4096 characters.");
  const read = readBlueprintDocument(source.sourceText, ctx.registry);
  if (read.status === "rejected")
    throw new QbgError(4, "SOURCE_REJECTED", "Check the Blueprint v2 structure.", read.diagnostics);
  if (!read.semanticValid)
    throw new QbgError(5, "SEMANTIC_INVALID", "Resolve the blueprint diagnostics before requesting a proposal.", read.diagnostics);
  mode ??= read.nodes.length ? "modify" : "draft";
  if (!["draft", "connect", "modify"].includes(mode))
    throw new QbgError(2, "INVALID_MODE", "Use --mode draft, connect or modify.");

  const { result } = await handleSuggestionRequest({
    protocolVersion: 2, requestId: "qbg", operation: "suggest", registry: ctx.bundle,
    language: /\p{Script=Han}/u.test(prompt) ? "zh_CN" : "en", mode, prompt, sourceText: source.sourceText,
  });
  if (result.status === "failed") {
    const clarify = result.code === "NEEDS_DETAIL" || result.code.startsWith("AMBIGUOUS_") || result.code.endsWith("_UNCLEAR");
    if (result.code === "AMBIGUOUS_REQUEST") {
      const message = /\p{Script=Han}/u.test(prompt)
        ? "请在 --prompt 中保留一种方案，或按顺序列出所有步骤，再运行 qbg suggest。"
        : "Keep one option or list the steps in order in --prompt, then run qbg suggest again.";
      throw new QbgError(2, result.code, message, result.diagnostics.map(d =>
        d.code === result.code ? { ...d, message } : d));
    }
    throw new QbgError(clarify ? 2 : 5, result.code, result.message, result.diagnostics);
  }
  if (result.status !== "suggested") throw new QbgError(1, "NO_PROPOSAL", "No edits were returned.");
  const { edits, changes, affectedNodeIds, affectedEdgeIds } = result;
  return { data: { file: source.file, mode, sha256: source.sha256, writeState: "not-written",
    ops: edits, changes, affectedNodeIds, affectedEdgeIds } };
}
