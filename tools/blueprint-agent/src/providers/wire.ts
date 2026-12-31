import type { Arguments, ModelReply, ToolCall, Usage } from "../contracts.ts";
import { invalidResponse, packets, parseJson } from "./events.ts";

function object(value: unknown): Arguments {
  if (!value || typeof value !== "object" || Array.isArray(value)) invalidResponse();
  return value as Arguments;
}

function text(value: unknown): string {
  if (value == null) return "";
  if (typeof value !== "string") invalidResponse();
  return value;
}

function count(value: unknown): number {
  if (typeof value !== "number" || !Number.isSafeInteger(value) || value < 0) invalidResponse();
  return value;
}

function usage(value: unknown, previous: Usage | undefined, finalized = false): Usage {
  const data = object(value);
  const details = object(data.prompt_tokens_details ?? {});
  const inputTokens = count(data.prompt_tokens);
  const outputTokens = count(data.completion_tokens);
  const cacheReadTokens = count(data.prompt_cache_hit_tokens ?? details.cached_tokens ?? 0);
  const cacheWriteTokens = count(details.cache_write_tokens ?? 0);
  // A DeepSeek cache miss does not guarantee a write. Cache and reasoning counts
  // are already part of input and output, respectively.
  if (cacheReadTokens > inputTokens || cacheWriteTokens > inputTokens) invalidResponse();
  if (data.total_tokens != null && count(data.total_tokens) !== inputTokens + outputTokens) invalidResponse();
  // Compatible servers may stream running totals. Never roll a counter back
  // or let a trailing usage-only packet replace an already final report.
  const next = { inputTokens, outputTokens, cacheReadTokens, cacheWriteTokens };
  if (previous) {
    for (const field of ["inputTokens", "outputTokens", "cacheReadTokens", "cacheWriteTokens"] as const) {
      if (finalized ? next[field] !== previous[field] : next[field] < previous[field]) invalidResponse();
    }
  }
  return next;
}

interface PartialCall { id: string; name: string; args: string }

function appendCalls(calls: Map<number, PartialCall>, fragments: unknown, stream: boolean) {
  if (!Array.isArray(fragments)) invalidResponse();
  for (const [position, value] of fragments.entries()) {
    const call = object(value);
    const index = stream ? count(call.index) : position;
    if (index >= 128 || (call.type != null && call.type !== "function")) invalidResponse();
    const fn = object(call.function ?? {});
    const entry = calls.get(index) ?? { id: "", name: "", args: "" };
    entry.id += text(call.id);
    entry.name += text(fn.name);
    entry.args += text(fn.arguments);
    calls.set(index, entry);
  }
}

function finishCalls(calls: Map<number, PartialCall>): ToolCall[] {
  const ids = new Set<string>();
  const result: ToolCall[] = [];
  for (let i = 0; i < calls.size; i++) {
    const entry = calls.get(i);
    if (!entry || !/^[\x21-\x7e]{1,256}$/.test(entry.id) || ids.has(entry.id)
      || !/^[\w-]{1,64}$/.test(entry.name)) invalidResponse();
    ids.add(entry.id);
    result.push({ id: entry.id, name: entry.name, arguments: object(parseJson(entry.args)) });
  }
  return result;
}

/** Never publish a credential, even when its characters span several SSE events. */
function safeDeltas(key: string, onDelta: (text: string) => void) {
  let held = "";
  return (delta: string, done = false) => {
    const value = held + delta;
    if (key && value.includes(key)) invalidResponse();
    let tail = done || !key ? 0 : Math.min(value.length, key.length - 1);
    while (tail > 0 && !key.startsWith(value.slice(-tail))) tail--;
    const split = value.length - tail;
    held = value.slice(split);
    if (split) onDelta(value.slice(0, split));
  };
}

export async function readReply(
  response: Response, stream: boolean, keepReasoning: boolean, tools: boolean,
  key: string, onDelta: (text: string) => void,
): Promise<ModelReply> {
  const result: ModelReply = { content: "" };
  const calls = new Map<number, PartialCall>();
  const emit = safeDeltas(key, onDelta);
  let finish = "";
  let finalUsage = false;
  for await (const raw of packets(response, stream)) {
    const packet = object(raw);
    if (packet.error != null || !Array.isArray(packet.choices)) invalidResponse();
    if (packet.model != null) {
      const model = text(packet.model);
      if (!model.trim() || model.length > 256 || /[\x00-\x1f\x7f]/.test(model)
        || (result.actualModel && result.actualModel !== model)) invalidResponse();
      result.actualModel = model;
    }
    if (stream && packet.choices.length === 0 && packet.usage != null) {
      if (!finish) invalidResponse();
      result.usage = usage(packet.usage, result.usage, finalUsage);
      finalUsage = true;
      continue;
    }
    if (finish || packet.choices.length !== 1) invalidResponse();
    const choice = object(packet.choices[0]);
    if (choice.index != null && choice.index !== 0) invalidResponse();
    const msg = object(stream ? choice.delta : choice.message);
    if ((msg.role != null && msg.role !== "assistant") || msg.refusal || msg.function_call) invalidResponse();
    if (keepReasoning && msg.reasoning_content != null) {
      result.reasoning = (result.reasoning ?? "") + text(msg.reasoning_content);
    }
    const content = text(msg.content);
    result.content += content;
    if (stream && content) emit(content);
    if (msg.tool_calls != null) appendCalls(calls, msg.tool_calls, stream);
    finish = text(choice.finish_reason);
    if (packet.usage != null) {
      result.usage = usage(packet.usage, result.usage);
      finalUsage = !!finish;
    }
  }

  // Running totals alone cannot settle the request budget. Fully unmetered
  // endpoints leave usage absent for the kernel's fallback estimate.
  if (result.usage && !finalUsage) invalidResponse();
  if (calls.size) {
    if (!tools || finish !== "tool_calls") invalidResponse();
    result.toolCalls = finishCalls(calls);
  } else if (finish !== "stop" || !result.content.trim()) {
    invalidResponse();
  }
  if (key && JSON.stringify(result).includes(key)) invalidResponse();
  if (stream) emit("", true);
  else if (result.content) emit(result.content, true);
  return result;
}
