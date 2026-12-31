import { AgentError, type Arguments, type Tool } from "../contracts.ts";
import { MAX_FILE_BYTES, MAX_FILES, type Workspace } from "../workspace/index.ts";
import { isManifest, moduleFile } from "./layout.ts";
import { locate, sourceInfo } from "./source.ts";
import { inspectProject } from "./state.ts";
import { list, readPage, searchContent } from "./text.ts";

export { projectContext, projectState } from "./state.ts";

function invalidSource(): never {
  throw new AgentError("INVALID_ARGUMENTS", "Provide a relative path or matching module nodeId.");
}

function textPath(value: unknown): string {
  if (typeof value !== "string" || !value) invalidSource();
  if (isManifest(value))
    throw new AgentError("SENSITIVE_FILE", "Use read_source for generation metadata. Raw manifests are excluded.");
  return value;
}

async function readSource(workspace: Workspace, args: Arguments, signal: AbortSignal) {
  if (args.nodeId !== undefined &&
      (typeof args.nodeId !== "string" || !/^[A-Za-z0-9][A-Za-z0-9_-]{0,79}$/.test(args.nodeId))) invalidSource();
  const requested = args.path === undefined ? undefined : textPath(args.path);
  const owner = requested && moduleFile(requested)?.nodeId;
  if (requested && args.nodeId !== undefined && owner !== args.nodeId) invalidSource();
  const nodeId = args.nodeId ?? owner;
  if (!requested && !nodeId) invalidSource();

  const paths = await workspace.list(signal);
  const located = nodeId ? locate(paths, nodeId) : undefined;
  const path = requested ?? located?.path;
  if (!path) {
    if (!located?.related.length)
      throw new AgentError("SOURCE_NOT_FOUND", "No visible source for this node. Try search_files.");
    return { untrusted: true, nodeId, requiresPath: true, ...located };
  }

  const file = await workspace.read(textPath(path), signal);
  const page = readPage(file, args);
  const source = await sourceInfo(workspace, file, paths, signal);
  return { ...page, source, related: located?.related ?? [], relatedTruncated: located?.relatedTruncated ?? false };
}

const integer = (minimum: number, maximum: number) => ({ type: "integer", minimum, maximum });
const query = { type: "string", minLength: 1, maxLength: 128, pattern: "^[^\\r\\n]+$" };
const offset = integer(0, MAX_FILES);
const page = { offset, limit: integer(1, 100) };
const range = {
  path: { type: "string", minLength: 1, maxLength: 2048 },
  startLine: integer(1, MAX_FILE_BYTES),
  startColumn: integer(1, MAX_FILE_BYTES),
  lineCount: integer(1, 200),
  expectedSha256: { type: "string", pattern: "^[a-f0-9]{64}$" },
};

function tool(name: string, description: string, properties: Arguments, required: string[], execute: Tool["execute"]): Tool {
  return {
    name, description, access: "read",
    parameters: { type: "object", properties, required, additionalProperties: false },
    async execute(args, context) {
      if (!args || typeof args !== "object" || Array.isArray(args) || Object.keys(args).some(key => !Object.hasOwn(properties, key)))
        throw new AgentError("INVALID_ARGUMENTS", "Unknown project tool argument.");
      return execute(args, context);
    },
  };
}

/** All reads use the workspace selected by the host. Arguments cannot select
 * a new root, opt into hidden files, execute actions or grant permissions. */
export function projectTools(workspace: Workspace): Tool[] {
  return [
    tool("inspect_project", "Current workspace state and bounded directory, blueprint and source index.", {}, [],
      (_args, { signal }) => inspectProject(workspace, signal)),
    tool("list_files", "List visible relative paths. Continue with offset = nextOffset.", page, [],
      (args, { signal }) => list(workspace, args, signal, false)),
    tool("search_files", "Find paths by literal case-insensitive substring. Continue with offset = nextOffset.",
      { ...page, query }, ["query"], (args, { signal }) => list(workspace, args, signal, true)),
    tool("search_content", "Find a literal case-sensitive string, one excerpt per line. Continue with offset = nextOffset and startLine = nextLine.",
      { query, offset, startLine: range.startLine, limit: integer(1, 40) }, ["query"],
      (args, { signal }) => searchContent(workspace, args, signal)),
    tool("read_file", "Read relative UTF-8 text. Continue at nextLine and nextColumn (1-based) with expectedSha256.",
      range, ["path"], async (args, { signal }) => readPage(await workspace.read(textPath(args.path), signal), args)),
    tool("read_source", "Read by path or nodeId. Use a related path if ambiguous. Preserve unknown or edited code. Continue at nextLine and nextColumn with expectedSha256.",
      { ...range, nodeId: { type: "string", pattern: "^[A-Za-z0-9][A-Za-z0-9_-]{0,79}$" } }, [],
      (args, { signal }) => readSource(workspace, args, signal)),
  ];
}
