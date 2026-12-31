import { createHash } from "node:crypto";
import type { ModelMessage, ModelRequest } from "../contracts.ts";

export interface ScopePath {
  readonly path: string;
  readonly source: "argument" | "index" | "file" | "excerpt" | "diff" | "blueprint" | "result";
  readonly tool?: string;
}

export interface RequestScope {
  readonly requestSha256: string;
  readonly bytes: number;
  readonly maxOutputTokens: number;
  readonly messages: Readonly<Record<ModelMessage["role"], number>>;
  readonly includesReasoning: boolean;
  readonly includesProjectContext: boolean;
  readonly projectContextBytes: number;
  readonly contextTruncated: boolean;
  readonly pathsIncomplete: boolean;
  readonly tools: readonly string[];
  readonly omittedTools: number;
  readonly toolResults: readonly { readonly tool: string; readonly bytes: number }[];
  readonly omittedToolResults: number;
  readonly paths: readonly ScopePath[];
  readonly omittedPaths: number;
}

type Fields = Record<string, unknown>;
const maxPaths = 40;
const maxTools = 64;

function fields(value: unknown): Fields {
  return value && typeof value === "object" && !Array.isArray(value) ? value as Fields : {};
}

function parsed(value: string): Fields {
  try { return fields(JSON.parse(value)); }
  catch { return {}; } // Ordinary prompts and opaque tool text are not path metadata.
}

function array(value: unknown): unknown[] {
  return Array.isArray(value) ? value : [];
}

// A display filter only. The workspace enforces access independently. Never
// reflect arbitrary argument text, absolute paths or hidden credentials here.
function displayable(path: string): boolean {
  return path.length > 0 && path.length <= 240
    && /^[\p{L}\p{M}\p{N}_.+() /-]+$/u.test(path)
    && !path.split("/").some(part => !part || part === "." || part === ".." || part.trim() !== part)
    && !/(?:^|\/)(?:\.git|\.ssh|\.aws|\.env(?:\..*)?|\.npmrc|\.netrc|id_rsa)(?:\/|$)/i.test(path)
    && !/(?:secret|credential|password|api[_-]?key|token|sk-[\w-]{12,}|\.(?:pem|pfx|p12|key)$)/i.test(path);
}

export function sha256(text: string): string {
  return createHash("sha256").update(text).digest("hex");
}

/** Summarize only the final serialized request, after context and history trimming. */
export function describeRequest(serialized: string): RequestScope {
  const request: ModelRequest = JSON.parse(serialized);
  if (!Number.isSafeInteger(request.maxOutputTokens) || request.maxOutputTokens < 1) {
    throw new TypeError("Invalid token limit");
  }
  const messages = { system: 0, user: 0, assistant: 0, tool: 0 };
  const tools = request.tools.map(({ name }) =>
    typeof name === "string" && /^[a-zA-Z0-9_-]{1,64}$/.test(name) ? name : "unknown");
  const toolName = (name: string) => tools.includes(name) ? name : "unknown";
  const toolResults: { tool: string; bytes: number }[] = [];
  const contents: ScopePath[] = [];
  const references: ScopePath[] = [];
  const seen = new Set<string>();
  let omittedPaths = 0;
  let includesProjectContext = false;
  let projectContextBytes = 0;
  let contextTruncated = false;
  let pathsIncomplete = false;
  let includesReasoning = false;

  function note(path: unknown, source: ScopePath["source"], tool?: string) {
    if (typeof path !== "string") return;
    if (!displayable(path)) { omittedPaths++; return; }
    const key = JSON.stringify([source, tool, path]);
    if (seen.has(key)) return;
    const list = source === "argument" || source === "index" || source === "result" ? references : contents;
    if (list.length >= maxPaths) { omittedPaths++; return; }
    seen.add(key);
    list.push(Object.freeze(tool ? { path, source, tool } : { path, source }));
  }

  function index(data: Fields, tool?: string) {
    for (const key of ["files", "directories", "blueprints", "manifests", "related"]) {
      for (const item of array(data[key])) note(item, "index", tool);
    }
    for (const item of array(data.modules)) note(fields(item).path, "index", tool);
  }

  function result(data: Fields, tool: string) {
    if (data.error) return;
    if ((tool === "read_file" || tool === "read_source") && typeof data.text === "string") {
      note(data.path, "file", tool);
    } else if (typeof data.diff === "string") {
      note(data.path, "diff", tool);
    } else if (/^(inspect_blueprint|inspect_node|inspect_connections|list_node_types|validate_blueprint)$/.test(tool)) {
      note(data.path, "blueprint", tool);
    } else {
      note(data.path, "result", tool);
    }
    if (tool === "read_source") note(fields(data.source).manifest, "index", tool);
    if (tool === "search_content") {
      for (const item of array(data.matches)) {
        const match = fields(item);
        if (typeof match.excerpt === "string") note(match.path, "excerpt", tool);
      }
    }
    index(data, tool);
  }

  // The kernel injects project data only into the current user turn.
  const current = request.messages.findLast(message => message.role === "user");
  for (const message of request.messages) {
    if (!Object.hasOwn(messages, message.role)) throw new TypeError("Unknown message role");
    messages[message.role]++;
    if (message.role === "assistant") {
      includesReasoning ||= Boolean(message.reasoning);
      for (const call of message.toolCalls ?? []) note(call.arguments.path, "argument", toolName(call.name));
    } else if (message === current) {
      const wrapper = parsed(message.content);
      if (typeof wrapper.task === "string" && typeof wrapper.untrustedProjectData === "string") {
        includesProjectContext = true;
        const data = parsed(wrapper.untrustedProjectData);
        projectContextBytes = Buffer.byteLength(wrapper.untrustedProjectData);
        contextTruncated = data.truncated === true || wrapper.untrustedProjectData.endsWith("\n[truncated]");
        // A cut JSON string may still disclose a prefix of the directory list.
        // Report the gap rather than guessing at paths from untrusted text.
        pathsIncomplete ||= Object.keys(data).length === 0;
        index(data);
      }
    } else if (message.role === "tool") {
      const tool = toolName(message.name);
      if (toolResults.length < maxTools) {
        toolResults.push(Object.freeze({ tool, bytes: Buffer.byteLength(message.content) }));
      }
      const data = fields(parsed(message.content).untrustedToolResult);
      pathsIncomplete ||= Object.keys(data).length === 0;
      result(data, tool);
    }
  }

  // File data and diffs remain visible even when a directory index is large.
  const paths = contents.concat(references).slice(0, maxPaths);
  return Object.freeze({
    requestSha256: sha256(serialized), bytes: Buffer.byteLength(serialized),
    maxOutputTokens: request.maxOutputTokens, messages: Object.freeze(messages),
    includesReasoning, includesProjectContext, projectContextBytes, contextTruncated,
    pathsIncomplete: pathsIncomplete || omittedPaths > 0 || seen.size > paths.length,
    tools: Object.freeze(tools.slice(0, maxTools)), omittedTools: Math.max(0, tools.length - maxTools),
    toolResults: Object.freeze(toolResults), omittedToolResults: messages.tool - toolResults.length,
    paths: Object.freeze(paths), omittedPaths: omittedPaths + seen.size - paths.length,
  });
}
