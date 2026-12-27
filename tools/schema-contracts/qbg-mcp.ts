// One UTF-8 JSON-RPC message per line. Only protocol responses go to stdout.
import { once } from "node:events";
import type { Readable, Writable } from "node:stream";
import { indexJsonValueSpans, JsonSpanError, JSON_SPAN_LIMITS, type JsonValueSpan } from "./json-value-spans.js";
import { decode } from "./qbg-core.js";
import { bindTools, RpcError, type Run, tools } from "./qbg-mcp-tools.js";

const modern = "2026-07-28";
const legacy = ["2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"];
const supported = [modern, ...legacy];
const serverInfo = { name: "qbg", version: "0.1.0" };
const capabilities = { tools: {} };
const instructions = "Use paths under the server root. Preview apply and compile before setting dryRun to false.";
const prefix = "io.modelcontextprotocol/";
const cache = { ttlMs: 300_000, cacheScope: "private" };

type Dict = Record<string, unknown>;
type Id = string | number;
const record = (x: unknown): x is Dict => typeof x === "object" && x !== null && !Array.isArray(x);
const validId = (x: unknown): x is Id => typeof x === "string" || Number.isSafeInteger(x);
const badParams = (message: string) => new RpcError(-32602, message);
const clientInfo = (x: unknown) => record(x) && typeof x.name === "string" && typeof x.version === "string";

function session(call: ReturnType<typeof bindTools>) {
  let negotiated: string | undefined;
  const dispatch = async (method: string, raw: unknown, ops?: string) => {
    const params = raw === undefined ? {} : raw;
    if (!record(params)) throw badParams("Expected a params object.");
    const meta = params._meta === undefined ? {} : params._meta;
    if (!record(meta)) throw badParams("Expected a _meta object.");
    const version = meta[prefix + "protocolVersion"];
    // 2026-07-28 clients declare capabilities on each independent request.
    // Legacy clients negotiate their version once with initialize instead.
    if (version === undefined && method === "initialize") {
      const requested = params.protocolVersion;
      if (typeof requested !== "string" || !record(params.capabilities) || !clientInfo(params.clientInfo))
        throw badParams("Expected protocolVersion, capabilities and clientInfo.");
      if (negotiated) throw badParams("Already initialized.");
      negotiated = legacy.includes(requested) ? requested : legacy[0];
      return { protocolVersion: negotiated, serverInfo, capabilities, instructions };
    }
    if (version === undefined && method === "ping") return {};
    const current = version !== undefined || !negotiated || method === "server/discover";
    if (current) {
      if (typeof version !== "string" || !record(meta[prefix + "clientCapabilities"]))
        throw badParams("Send initialize or include the protocolVersion and clientCapabilities in _meta.");
      if (version !== modern)
        throw new RpcError(-32022, "Unsupported protocol version", { supported, requested: version });
      const client = meta[prefix + "clientInfo"];
      if (client !== undefined && !clientInfo(client)) throw badParams("Invalid clientInfo.");
    }
    const result = current ? { resultType: "complete", _meta: { [prefix + "serverInfo"]: serverInfo } } : {};
    switch (method) {
      case "server/discover":
        return { ...result, ...cache, supportedVersions: supported, capabilities, instructions };
      case "tools/list":
        if (params.cursor !== undefined) throw badParams("No further pages. Omit cursor.");
        return { ...result, ...(current ? cache : {}), tools };
      case "tools/call": {
        const args = params.arguments === undefined ? {} : params.arguments;
        if (typeof params.name !== "string" || !record(args)) throw badParams("Expected tool name and argument object.");
        const envelope = await call(params.name, args, ops);
        return { ...result, content: [{ type: "text", text: JSON.stringify(envelope) }],
          structuredContent: envelope, isError: !envelope.ok };
      }
      default: throw new RpcError(-32601, "Method not found");
    }
  };
  return { dispatch, batches: () => negotiated === "2025-03-26" };
}

// Limit memory before parsing. Discard the rest of an oversized frame, then
// resume at the next newline, including when a frame spans multiple chunks.
async function* frames(input: Readable) {
  let parts: Buffer[] = [], size = 0;
  for await (const chunk of input) {
    const bytes = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
    for (let start = 0; start < bytes.length;) {
      const lf = bytes.indexOf(10, start);
      const end = lf === -1 ? bytes.length : lf;
      size += end - start;
      if (size <= JSON_SPAN_LIMITS.sourceLength) parts.push(bytes.subarray(start, end));
      if (lf === -1) break;
      if (size) yield size > JSON_SPAN_LIMITS.sourceLength ? null : Buffer.concat(parts, size);
      parts = [];
      size = 0;
      start = end + 1;
    }
  }
  if (size) yield size > JSON_SPAN_LIMITS.sourceLength ? null : Buffer.concat(parts, size);
}

function parse(frame: Buffer | null) {
  if (!frame) throw new RpcError(-32600, "Message exceeds 8 MiB");
  try {
    const source = decode(frame, 2);
    const message: unknown = JSON.parse(source);
    const span = indexJsonValueSpans(source);
    const request = (entry: unknown, position: JsonValueSpan) => {
      if (!record(entry) || entry.jsonrpc !== "2.0" || typeof entry.method !== "string"
        || ("id" in entry && !validId(entry.id)) || "result" in entry || "error" in entry) return;
      const ops = position.members?.get("params")?.members?.get("arguments")?.members?.get("ops");
      return { id: entry.id as Id | undefined, method: entry.method, params: entry.params,
        ops: ops && source.slice(ops.start, ops.end) };
    };
    if (!Array.isArray(message)) return { batch: false, requests: [request(message, span)] };
    if (!message.length || message.length > 32) throw new RpcError(-32600, "Expected 1 to 32 requests");
    return { batch: true, requests: message.map((m, i) => request(m, span.items![i])) };
  } catch (e) {
    if (e instanceof RpcError) throw e;
    if (e instanceof JsonSpanError) throw new RpcError(-32600, e.message);
    throw new RpcError(-32700, "Parse error");
  }
}

function errorReply(id: Id | null, e: unknown) {
  const { code, message, data } = e instanceof RpcError ? e : new RpcError(-32603, "Internal error");
  // MCP error IDs are optional strings or integers. Omit unknown IDs on the wire.
  return { jsonrpc: "2.0", id: id ?? undefined, error: { code, message, data } };
}

export async function serveMcp(run: Run, root: string,
  input: Readable = process.stdin, output: Writable = process.stdout): Promise<void> {
  const { dispatch, batches } = session(bindTools(run, root));
  const send = async (message: unknown) => {
    if (!output.write(JSON.stringify(message) + "\n")) await once(output, "drain");
  };
  // Serialize access to project files while still receiving cancellations.
  // A commit already in progress must finish its own atomic write protocol.
  const pending = new Map<Id, { cancelled: boolean }>();
  function schedule(request: ReturnType<typeof parse>["requests"][number], batch: boolean) {
    if (!request || (batch && request.method === "initialize"))
      return () => errorReply(null, new RpcError(-32600, "Invalid Request"));
    const { id, method, params, ops } = request;
    if (id === undefined) {
      if (method === "notifications/cancelled" && record(params) && validId(params.requestId)) {
        const job = pending.get(params.requestId);
        if (job) job.cancelled = true;
      }
      return;
    }
    if (pending.has(id)) return () => errorReply(id, new RpcError(-32600, "Duplicate pending request ID"));
    const job = { cancelled: false };
    pending.set(id, job);
    return async () => {
      try {
        if (job.cancelled) return;
        const result = await dispatch(method, params, ops);
        if (!job.cancelled) return { jsonrpc: "2.0", id, result };
      } catch (e) {
        if (!job.cancelled) return errorReply(id, e);
      } finally {
        pending.delete(id);
      }
    };
  }

  let tail = Promise.resolve(), queuedBytes = 0;
  for await (const frame of frames(input)) {
    let parsed: ReturnType<typeof parse>;
    try { parsed = parse(frame); }
    catch (e) { await send(errorReply(null, e)); continue; }
    const { requests, batch } = parsed;
    // Only the 2025-03-26 revision allows JSON-RPC batches. Initialization
    // must be a separate request and may still be in the queue.
    if (batch) {
      await tail;
      if (!batches()) {
        await send(errorReply(null, new RpcError(-32600, "Batch not supported in this protocol version")));
        continue;
      }
    }
    const jobs = requests.map(request => schedule(request, batch));
    if (!jobs.some(Boolean)) continue;
    const bytes = frame!.length;
    queuedBytes += bytes;
    tail = tail.then(async () => {
      const replies = [];
      for (const job of jobs) {
        const reply = await job?.();
        if (reply) replies.push(reply);
      }
      if (replies.length) await send(batch ? replies : replies[0]);
      queuedBytes -= bytes;
    });
    if (pending.size >= 32 || queuedBytes >= JSON_SPAN_LIMITS.sourceLength) await tail;
  }
  await tail;
}
