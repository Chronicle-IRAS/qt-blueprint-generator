import { AgentError } from "../contracts.ts";

export function invalidResponse(): never {
  // JSON.parse and fetch errors can contain response fragments or a private URL.
  throw new AgentError("INVALID_RESPONSE", "The model returned an invalid or incomplete response.");
}

export function parseJson(value: string): unknown {
  try {
    return JSON.parse(value);
  } catch {
    return invalidResponse();
  }
}

async function* chunks(body: NonNullable<Response["body"]>) {
  const reader = body.getReader();
  const decoder = new TextDecoder("utf-8", { fatal: true });
  function decode(value?: Uint8Array): string {
    try {
      return decoder.decode(value, { stream: value !== undefined });
    } catch {
      return invalidResponse();
    }
  }
  let size = 0;
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) break;
      size += value.byteLength;
      if (size > 8 * 1024 * 1024) invalidResponse();
      const text = decode(value);
      if (text) yield text;
    }
    const tail = decode();
    if (tail) yield tail;
  } finally {
    // A provider may keep its HTTP connection open after the SSE terminator.
    await reader.cancel().catch(() => undefined);
    reader.releaseLock();
  }
}

/** SSE lines are independent of both UTF-8 code point boundaries and network reads. */
async function* lines(body: NonNullable<Response["body"]>) {
  let pending = "";
  let previousCR = false;
  for await (const chunk of chunks(body)) {
    const text: string = previousCR && chunk.startsWith("\n") ? chunk.slice(1) : chunk;
    previousCR = text.endsWith("\r");
    const split = text.split(/\r\n|[\r\n]/);
    if (split.length === 1) {
      pending += text;
      continue;
    }
    yield pending + split[0]!;
    pending = split.pop()!;
    for (let i = 1; i < split.length; i++) yield split[i]!;
  }
  if (pending) yield pending;
  yield "";
}

export async function* packets(response: Response, stream: boolean): AsyncGenerator<unknown> {
  if (!response.body) invalidResponse();
  if (!stream) {
    let json = "";
    for await (const chunk of chunks(response.body)) json += chunk;
    yield parseJson(json);
    return;
  }

  const data: string[] = [];
  for await (const line of lines(response.body)) {
    if (line.startsWith("data:")) data.push(line.slice(5).replace(/^ /, ""));
    if (line !== "" || data.length === 0) continue;
    const value = data.join("\n");
    data.length = 0;
    if (value.trim() === "[DONE]") return;
    yield parseJson(value);
  }
  // A truncated tool call must never become executable.
  invalidResponse();
}
