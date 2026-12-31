import { createHash } from "node:crypto";
import { AgentError, type Turn } from "../contracts.ts";
import { checkText } from "../workspace/index.ts";

export const MAX_BYTES = 32 * 1024;
const MAX_TURNS = 12;
const MAX_TEXT = 2048;
const SHA256 = /^[0-9a-f]{64}$/;

export interface SessionRecord {
  id: string;
  revision: number;
  binding: string;
  state: string;
  history: Turn[];
}

export function digest(value: string): string {
  return createHash("sha256").update(value).digest("hex");
}

export function invalid(): never {
  throw new AgentError("SESSION_INVALID", "Invalid session ID or damaged session data.");
}

export function validateId(id: string): void {
  if (typeof id !== "string" || !/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(id)) invalid();
}

// Inspect the complete text before clipping. Do not keep half a sensitive
// exchange, provider reasoning tags or serialized tool transcripts.
function excerpt(text: unknown): string | undefined {
  if (typeof text !== "string") invalid();
  if (text.length > 64 * 1024) return;
  try { checkText(text); } catch { return; }
  if (/(?:\b(?:sk-|gh[pousr]_|github_pat_|xox[baprs]-)|\bbearer\s|-----BEGIN |(?:api[ _-]?key|password|passphrase|token|secret|authorization)["']?\s*[:=]|密钥|密码)/iu.test(text) ||
      /<\/?(?:think(?:ing)?|reasoning|tool(?:_call|_result)?)(?:[\s>]|$)|"(?:reasoning(?:_content)?|tool_calls?|toolCallId)"\s*:/i.test(text)) return;
  if (text.length <= MAX_TEXT) return text;
  return text.slice(0, MAX_TEXT - 1).replace(/[\ud800-\udbff]$/u, "") + "…";
}

export function boundedHistory(input: readonly Turn[]): Turn[] {
  if (!Array.isArray(input)) invalid();
  const history: Turn[] = [];
  let budget = MAX_BYTES - 1024;
  for (const turn of input.slice(-MAX_TURNS).reverse()) {
    if (!turn || typeof turn !== "object") invalid();
    const user = excerpt(turn.user);
    const assistant = excerpt(turn.assistant);
    if (user === undefined || assistant === undefined) continue;
    // Pick fields explicitly. Never serialize the caller's object or toJSON.
    const pair = { user, assistant };
    budget -= Buffer.byteLength(JSON.stringify(pair)) + 1;
    if (budget < 0) break;
    history.unshift(pair);
  }
  return history;
}

export function encode(record: SessionRecord): string {
  const { id, revision, binding, state, history } = record;
  const data = { version: 1, id, revision, binding, state, history };
  return JSON.stringify({ ...data, checksum: digest(JSON.stringify(data)) }) + "\n";
}

export function decode(raw: string, id: string): SessionRecord {
  let data: SessionRecord;
  try { data = JSON.parse(raw); } catch { invalid(); }
  if (!data || data.id !== id || !Number.isSafeInteger(data.revision) || data.revision < 1 ||
      typeof data.binding !== "string" || !SHA256.test(data.binding) ||
      typeof data.state !== "string" || !SHA256.test(data.state)) invalid();
  const record = { ...data, history: boundedHistory(data.history) };
  // The canonical round trip checks the version, shape, bounds, and checksum.
  // The checksum detects corruption. It is not a trust grant for these turns.
  if (encode(record) !== raw) invalid();
  return record;
}
