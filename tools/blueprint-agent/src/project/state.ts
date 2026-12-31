import { createHash } from "node:crypto";
import type { TaskContext } from "../contracts.ts";
import type { Workspace, WorkspaceEntry } from "../workspace/index.ts";
import { isManifest, moduleFile } from "./layout.ts";

// Freshness hint for session restore, never permission to edit. Fingerprint all
// visible entries without reading source bodies just to start a conversation.
// The patch gate separately verifies file bytes and identity at approval time.
function fingerprint(workspace: Workspace, entries: WorkspaceEntry[]): string {
  const digest = createHash("sha256").update(JSON.stringify(workspace.identity));
  for (const { path, identity, bytes, modified } of entries)
    digest.update(JSON.stringify([path, identity, bytes, modified]));
  return digest.digest("hex");
}

async function inventory(workspace: Workspace, signal?: AbortSignal) {
  const entries = await workspace.inventory(signal);
  entries.sort((a, b) => a.path < b.path ? -1 : a.path > b.path ? 1 : 0);
  return { entries, projectState: fingerprint(workspace, entries) };
}

/** A change token, containing no project text or absolute paths. */
export async function projectState(workspace: Workspace, signal?: AbortSignal): Promise<string> {
  return (await inventory(workspace, signal)).projectState;
}

/** Only directory metadata goes into the automatic prompt. Graph and source
 * contents require separate, authorized tools. Never include partial paths. */
export async function inspectProject(workspace: Workspace, signal: AbortSignal, compact = false) {
  const { entries, projectState } = await inventory(workspace, signal);
  const paths = entries.map(entry => entry.path);
  const directories = new Set<string>();
  const files: string[] = [];
  const modules: { nodeId: string; path: string }[] = [];
  const blueprints: string[] = [];
  const manifests: string[] = [];
  for (const path of paths) {
    if (path.includes("/")) directories.add(path.slice(0, path.indexOf("/")));
    if (isManifest(path)) manifests.push(path);
    if (/(^|\/)blueprint\.json$/i.test(path) && !/(^|\/)src\/contracts\//i.test(path))
      blueprints.push(path);
    else if (!path.includes("/") && !isManifest(path)) files.push(path);
    const source = moduleFile(path);
    if (source?.role === "implementation") modules.push({ nodeId: source.nodeId, path });
  }

  let truncated = false;
  const sample = <T>(items: T[], allowance: number) => {
    const result: T[] = [];
    for (const item of items) {
      const cost = JSON.stringify(item).length + 1;
      if (cost > allowance) {
        truncated = true;
        continue;
      }
      allowance -= cost;
      result.push(item);
    }
    return result;
  };
  const size = compact ? 1 : 5;
  return {
    untrusted: true,
    projectState,
    fileCount: paths.length,
    directories: sample([...directories], 160 * size),
    files: sample(files, 160 * size),
    blueprints: sample(blueprints, 220 * size),
    manifests: sample(manifests, 180 * size),
    modules: sample(modules, 460 * size),
    truncated,
  };
}

export async function projectContext(workspace: Workspace, context: TaskContext): Promise<string> {
  return JSON.stringify(await inspectProject(workspace, context.signal, true));
}
