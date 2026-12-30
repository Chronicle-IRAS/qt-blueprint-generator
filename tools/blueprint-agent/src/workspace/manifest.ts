// Match WorkspaceIo::loadManifest. An incomplete record means the Qt editor
// cannot establish ownership, so generated-project files stay read-only.
export interface QtManifest {
  version: 1 | 2;
  blueprintSha256: string;
  modules: string[];
  protectedFiles: Record<string, string>;
  files: Record<string, { nodeId: string; generationId: string; sha256: string }>;
  batches: Record<string, {
    nodeId: string;
    model: string;
    promptSha256: string;
    summary: string;
    state: "active" | "cancelled";
    files: Record<string, {
      sha256: string;
      baselineSha256: string;
      state: "pending" | "accepted" | "rejected";
    }>;
  }>;
}

function record(value: unknown, size?: number): value is Record<string, unknown> {
  return !!value && typeof value === "object" && !Array.isArray(value) &&
    (size === undefined || Object.keys(value).length === size);
}

function hash(value: unknown): value is string {
  return typeof value === "string" && /^[a-f0-9]{64}$/.test(value);
}

function safePath(name: string): boolean {
  return name.length <= 2048 && name.split("/").every(part =>
    /^[A-Za-z0-9_.-]+$/.test(part) && !part.endsWith(".") &&
    !/^(?:con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\.|$)/i.test(part));
}

function safeId(value: unknown): value is string {
  return typeof value === "string" && /^[A-Za-z0-9][A-Za-z0-9_-]{0,79}$/.test(value) && safePath(value);
}

function owned(name: string, node: string): boolean {
  return safePath(name) && /\.(?:h|hpp|cpp|cc)$/.test(name) &&
    (name.startsWith("src/modules/" + node + "/implementation/") || name.startsWith("tests/" + node + "/"));
}

function unique(ids: Set<string>, id: string): boolean {
  const key = id.toLowerCase();
  if (ids.has(key)) return false;
  ids.add(key);
  return true;
}

export function isQtManifest(data: unknown): data is QtManifest {
  if (!record(data, 6) || (data.version !== 1 && data.version !== 2) ||
      !hash(data.blueprintSha256) || !Array.isArray(data.modules) ||
      !record(data.protectedFiles) || !Object.keys(data.protectedFiles).length ||
      !record(data.files) || !record(data.batches)) return false;

  const ids = new Set<string>();
  for (const node of data.modules) if (!safeId(node) || !unique(ids, node)) return false;
  const modules = new Set(data.modules);
  for (const [name, digest] of Object.entries(data.protectedFiles))
    if (!safePath(name) || !hash(digest)) return false;

  const generations = new Set<string>();
  for (const [id, batch] of Object.entries(data.batches)) {
    if (!safeId(id) || !unique(generations, id) || !record(batch, 6) ||
        !safeId(batch.nodeId) || !modules.has(batch.nodeId) ||
        typeof batch.model !== "string" || typeof batch.summary !== "string" || !hash(batch.promptSha256) ||
        (batch.state !== "active" && batch.state !== "cancelled") ||
        !record(batch.files) || !Object.keys(batch.files).length) return false;
    const paths = new Set<string>();
    for (const [name, file] of Object.entries(batch.files)) {
      if (!owned(name, batch.nodeId) || Object.hasOwn(data.protectedFiles, name) || !unique(paths, name) ||
          !record(file, 3) || !hash(file.sha256) || (file.baselineSha256 !== "" && !hash(file.baselineSha256)) ||
          (file.state !== "pending" && file.state !== "accepted" && file.state !== "rejected")) return false;
    }
    // Reject a file used as another file's directory, in either insertion order.
    for (const name of paths) {
      for (let i = name.indexOf("/"); i >= 0; i = name.indexOf("/", i + 1))
        if (paths.has(name.slice(0, i))) return false;
    }
  }
  for (const [name, file] of Object.entries(data.files)) {
    if (!record(file, 3) || !safeId(file.nodeId) || !owned(name, file.nodeId) ||
        !hash(file.sha256) || !safeId(file.generationId) || !Object.hasOwn(data.batches, file.generationId)) return false;
    const batch = data.batches[file.generationId];
    if (!record(batch) || batch.nodeId !== file.nodeId || !record(batch.files) || !Object.hasOwn(batch.files, name))
      return false;
    const accepted = batch.files[name];
    if (!record(accepted) || accepted.state !== "accepted") return false;
  }
  return true;
}
