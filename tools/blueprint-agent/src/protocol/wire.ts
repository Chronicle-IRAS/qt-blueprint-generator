import type { Readable, Writable } from "node:stream";
import { AgentError, type Arguments } from "../contracts.ts";

export const maxInputBytes = 256 * 1024;
export const maxOutputBytes = 4 * 1024 * 1024;
export type Id = string | number;
export type Request = { id: Id; method: string; params: unknown };

export class RpcFault extends Error {
  readonly number: number;
  readonly code: string;

  constructor(number: number, code: string, message: string) {
    super(message);
    this.number = number;
    this.code = code;
  }
}

// Never echo arbitrary exception text, request bodies or filesystem paths.
const messages: Record<string, string> = {
  CANCELLED: "Task cancelled.",
  TIMEOUT: "Task timed out.",
  MODEL_REQUIRED: "Select a model and endpoint at startup.",
  MODEL_CHANGED: "The provider returned a different model.",
  REQUEST_BUDGET: "Request limit reached.",
  TOKEN_BUDGET: "Token limit reached.",
  MAX_STEPS: "Tool step limit reached.",
  CONTEXT_LIMIT: "Context limit reached.",
  APPROVAL_REJECTED: "Approval was declined.",
  APPROVAL_TIMEOUT: "Approval expired.",
  APPROVAL_STALE: "The approved request changed.",
  PERMISSION_DENIED: "Operation not permitted.",
  SESSION_NOT_FOUND: "Session not found.",
  SESSION_MISMATCH: "Session does not match the configured workspace or model.",
  SESSION_CONFLICT: "Session changed. Resume it again.",
  PROPOSAL_NOT_FOUND: "Proposal expired or unavailable.",
  STALE_FILE: "File changed. Review a new proposal.",
  STALE_PROJECT: "Workspace changed. Inspect it again.",
  WRITE_UNVERIFIED: "Check the current file before making more changes.",
};

export function publicFault(error: unknown): RpcFault {
  if (error instanceof RpcFault) return error;
  if (error instanceof AgentError && /^[A-Z][A-Z0-9_]{0,63}$/.test(error.code)) {
    return new RpcFault(-32010, error.code, messages[error.code] ?? "Agent operation failed.");
  }
  return new RpcFault(-32603, "INTERNAL_ERROR", "Internal error.");
}

export function invalidParams(): never {
  throw new RpcFault(-32602, "INVALID_PARAMS", "Invalid method parameters.");
}

// The buffer is reused only after the consumer has parsed the current frame.
// Discard an oversized frame through its LF without accumulating more chunks.
export async function* frames(input: Readable): AsyncGenerator<Buffer | null> {
  const buffer = Buffer.allocUnsafe(maxInputBytes);
  let length = 0;
  for await (const chunk of input) {
    const bytes = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
    for (let start = 0; start < bytes.length;) {
      const lf = bytes.indexOf(10, start);
      const end = lf === -1 ? bytes.length : lf;
      if (length >= 0) {
        if (length + end - start > maxInputBytes) {
          length = -1;
          yield null;
        } else {
          length += bytes.copy(buffer, length, start, end);
        }
      }
      if (lf === -1) break;
      if (length > 0 && !(length === 1 && buffer[0] === 13)) yield buffer.subarray(0, length);
      length = 0;
      start = lf + 1;
    }
  }
  if (length > 0) yield buffer.subarray(0, length);
}

const decoder = new TextDecoder("utf-8", { fatal: true });
const record = (value: unknown): value is Arguments =>
  value !== null && typeof value === "object" && !Array.isArray(value);

// All requests in v1 have a flat envelope and flat params. Count the JSON
// member separators outside strings to catch duplicate (even escaped) names
// before e.g. two different approved flags can be interpreted as one.
function memberCount(text: string): number {
  let count = 0, quoted = false;
  for (let i = 0; i < text.length; i++) {
    if (quoted && text[i] === "\\") i++;
    else if (text[i] === '"') quoted = !quoted;
    else if (!quoted && text[i] === ":") count++;
  }
  return count;
}

export function parse(frame: Buffer | null): Request | undefined {
  if (!frame) throw new RpcFault(-32600, "INPUT_LIMIT", "Request exceeds the frame limit.");
  let text: string, value: unknown;
  try {
    text = decoder.decode(frame);
    value = JSON.parse(text);
  } catch {
    throw new RpcFault(-32700, "PARSE_ERROR", "Invalid UTF-8 or JSON.");
  }
  if (!record(value) || value.jsonrpc !== "2.0" || typeof value.method !== "string" ||
      !value.method || Object.keys(value).some(k => !["jsonrpc", "id", "method", "params"].includes(k)) ||
      ("id" in value && !Number.isSafeInteger(value.id) &&
        !(typeof value.id === "string" && value.id.length > 0 && value.id.length <= 128))) {
    throw new RpcFault(-32600, "INVALID_REQUEST", "Invalid JSON-RPC request.");
  }
  const params = value.params === undefined ? {} : value.params;
  if (record(params) && memberCount(text) !== Object.keys(value).length + Object.keys(params).length) {
    throw new RpcFault(-32600, "INVALID_REQUEST", "Duplicate or nested request fields.");
  }
  // Client notifications never start work or grant permission.
  if (value.id === undefined) return;
  return { id: value.id as Id, method: value.method, params };
}

export function fields(params: unknown, ...expected: string[]): asserts params is Arguments {
  if (!record(params) || Object.keys(params).length !== expected.length ||
      !expected.every(key => Object.hasOwn(params, key))) invalidParams();
}

/** Serialize whole frames, including notifications from concurrent tasks. */
export class Output {
  private readonly stream: Writable;
  private pending = 0;
  private broken = false;
  private timeout?: NodeJS.Timeout;
  private flushed?: () => void;
  private readonly fail: () => void;

  constructor(input: Readable, output: Writable) {
    this.stream = output;
    this.fail = () => {
      if (this.broken) return;
      this.broken = true;
      this.release();
      input.destroy();
    };
    output.on("error", this.fail);
    output.once("close", this.close);
    if (!output.writable) this.fail();
  }

  get failed(): boolean { return this.broken; }

  private readonly close = () => {
    this.fail();
    this.detach();
  };

  private detach() {
    this.stream.off("error", this.fail);
    this.stream.off("close", this.close);
  }

  // Monitor backpressure without blocking stdin. In particular cancellation
  // and EOF must abort tasks even if the peer has stopped reading stdout.
  private watch() {
    this.timeout ??= setTimeout(this.fail, 15_000);
  }

  private release() {
    clearTimeout(this.timeout);
    this.timeout = undefined;
    this.flushed?.();
    this.flushed = undefined;
  }

  send(message: unknown): void {
    if (this.failed) return;
    const line = JSON.stringify(message) + "\n";
    const bytes = Buffer.byteLength(line);
    if (bytes > maxOutputBytes) throw new RpcFault(-32011, "OUTPUT_LIMIT", "Output exceeds the frame limit.");
    // The runtime emits synchronously. Bound memory even if its data source
    // outpaces a blocked pipe and never drop just part of an approval or diff.
    if (this.pending + bytes > 2 * maxOutputBytes) return this.fail();
    this.pending += bytes;
    try {
      const ready = this.stream.write(line, "utf8", error => {
        this.pending -= bytes;
        if (error) this.fail();
        else if (!this.pending) this.release();
      });
      if (!ready && this.pending && !this.failed) this.watch();
    } catch {
      this.fail();
    }
  }

  error(id: Id | null, reason: unknown): void {
    const { number, code, message } = publicFault(reason);
    this.send({ jsonrpc: "2.0", id, error: { code: number, message, data: { code } } });
  }

  async finish(): Promise<void> {
    if (this.pending && !this.failed) {
      this.watch();
      await new Promise<void>(resolve => { this.flushed = resolve; });
    }
    // Node can deliver 'error' after the write callback reports failure.
    // A failed or overflowing pipe retains its handler until 'close'.
    if (!this.failed) this.detach();
  }
}
