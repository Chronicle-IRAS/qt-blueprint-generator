import { AgentError } from "../contracts.ts";
import { isQtManifest, type Workspace, type WorkspaceFile } from "../workspace/index.ts";
import { moduleFile } from "./layout.ts";

type RecordMap = Record<string, unknown>;
type Provenance = "untracked" | "unverified" | "scaffold" | "accepted" | "review-edited" | "modified";

function record(value: unknown): value is RecordMap {
  return !!value && typeof value === "object" && !Array.isArray(value);
}

function lookup(value: unknown, key: string): unknown {
  return record(value) && Object.hasOwn(value, key) ? value[key] : undefined;
}

function hash(value: unknown): value is string {
  return typeof value === "string" && /^[a-f0-9]{64}$/.test(value);
}

function scaffold(baseline: unknown, actual: string): Provenance {
  if (baseline === undefined) return "untracked";
  if (!hash(baseline)) return "unverified";
  return baseline === actual ? "scaffold" : "modified";
}

// Mirrors candidate_store.cpp: the recorded approval may itself have been
// edited. A clean disk/approval comparison alone would lose those changes.
function qtOrigin(data: unknown, path: string, actual: string, protectedFile: boolean): Provenance {
  if (!isQtManifest(data)) return "unverified";
  if (protectedFile && moduleFile(path)?.role === "implementation") return "unverified";
  if (protectedFile) return scaffold(lookup(data.protectedFiles, path), actual);
  if (!Object.hasOwn(data.files, path)) return "untracked";

  const approved = data.files[path];
  if (approved.sha256 !== actual) return "modified";
  // isQtManifest verifies both own keys and the accepted node/path link.
  const original = data.batches[approved.generationId].files[path];
  return original.sha256 === actual ? "accepted" : "review-edited";
}

function qbgOrigin(data: unknown, path: string, actual: string, protectedFile: boolean): Provenance {
  // qbg-compile-output.ts stores generated scaffolding, never seed-once
  // implementation files. No manifest can opt those files out of protection.
  if (!protectedFile || moduleFile(path)?.role === "implementation") return "untracked";
  if (!record(data) || data.version !== 1 || typeof data.projectId !== "string" || !record(data.generated))
    return "unverified";
  return scaffold(lookup(data.generated, path), actual);
}

// Select an existing marker only by the location of the requested source.
// No path, text or instruction originating in the manifest is ever forwarded.
function marker(path: string, paths: string[]) {
  const qt = /^(.*\/)?generated-project\/(.+)$/i.exec(path);
  if (qt) {
    const manifest = (qt[1] ?? "") + "generation-manifest.json";
    if (paths.includes(manifest)) return { manifest, relative: qt[2], origin: qtOrigin };
  }
  const qbg = /^(.*\/)?(src\/.+|tests\/.+|CMakeLists\.txt)$/i.exec(path);
  if (qbg) {
    const manifest = (qbg[1] ?? "") + ".qbg-manifest.json";
    if (paths.includes(manifest)) return { manifest, relative: qbg[2], origin: qbgOrigin };
  }
}

// Ask the same policy that gates writes. Markers can add protection and
// cannot turn an unverified baseline into permission to replace user code.
async function protectedPath(workspace: Workspace, file: WorkspaceFile, signal: AbortSignal): Promise<boolean> {
  try {
    await workspace.assertEditable(file, signal);
    return false;
  } catch (error) {
    if (!(error instanceof AgentError && ["PATH_UNSAFE", "FILE_TOO_LARGE", "SENSITIVE_FILE"].includes(error.code))) throw error;
    await workspace.assertCurrent(file, signal);
    return true;
  }
}

export async function sourceInfo(workspace: Workspace, file: WorkspaceFile, paths: string[], signal: AbortSignal) {
  const protectedFile = await protectedPath(workspace, file, signal);
  const location = marker(file.path, paths);
  let provenance: Provenance = "untracked";
  if (location) {
    try {
      const manifest = await workspace.read(location.manifest, signal);
      provenance = location.origin(JSON.parse(manifest.text), location.relative, file.sha256, protectedFile);
    } catch (error) {
      if (!(error instanceof SyntaxError) && !(error instanceof AgentError &&
          ["ENCODING_INVALID", "SENSITIVE_FILE", "FILE_TOO_LARGE", "FILE_NOT_FOUND"].includes(error.code))) throw error;
      provenance = "unverified";
    }
    await workspace.assertCurrent(file, signal);
  }
  const manualChanges = provenance === "untracked" || provenance === "unverified" ? null
    : provenance === "modified" || provenance === "review-edited";
  return {
    ...(moduleFile(file.path) ?? { role: provenance === "scaffold" ? "scaffold" : "source" }),
    ...(location ? { manifest: location.manifest } : {}),
    provenance,
    manualChanges,
    protected: protectedFile,
    preserve: protectedFile || manualChanges !== false,
  };
}

/** Never guess between implementations. A header is a fallback only if
 * the module has no implementation translation unit. */
export function locate(paths: string[], nodeId: string) {
  const related = paths.filter(path => moduleFile(path)?.nodeId === nodeId);
  const implementation = related.filter(path => moduleFile(path)?.role === "implementation");
  const units = implementation.filter(path => /\.(?:c|cc|cpp|cxx|qml|js|ts|py)$/i.test(path));
  const roots = new Set(implementation.map(path => path.split(/(?:^|\/)src\/modules\//i)[0]));
  const candidates = roots.size <= 1 && units.length ? units : implementation;
  const bounded: string[] = [];
  let available = 2600;
  for (const path of [...new Set([...candidates, ...related])]) {
    available -= JSON.stringify(path).length + 1;
    if (available < 0) break;
    bounded.push(path);
  }
  return {
    path: candidates.length === 1 ? candidates[0] : undefined,
    related: bounded,
    relatedTruncated: bounded.length !== related.length,
  };
}
