import type { StreamFn } from "@earendil-works/pi-agent-core";
import { createAssistantMessageEventStream, type JsonValue, type ToolCall as PiCall,
  type TranscriptContext } from "@earendil-works/pi-ai";
import { AgentError, type ModelReply, type Usage } from "../contracts.ts";
import { invalidResponse, isRecord } from "./guards.ts";
import { assistant, estimate } from "./transcript.ts";

type Generate = (transcript: TranscriptContext, delta: (text: string) => void)
  => Promise<{ reply: ModelReply; usage: Usage }>;

function jsonValue(value: unknown, depth = 0): value is JsonValue {
  if (depth > 64) return false;
  if (value === null || typeof value === "string" || typeof value === "boolean") return true;
  if (typeof value === "number") return Number.isFinite(value);
  if (Array.isArray(value)) return value.every(item => jsonValue(item, depth + 1));
  return isRecord(value) && Object.values(value).every(item => jsonValue(item, depth + 1));
}

function checkedCalls(reply: ModelReply): PiCall[] {
  const ids = new Set<string>();
  const calls: PiCall[] = [];
  for (const call of reply.toolCalls ?? []) {
    if (!call || typeof call.id !== "string" || !/^[\x21-\x7e]{1,256}$/.test(call.id) || ids.has(call.id)
      || typeof call.name !== "string" || !/^[\w-]{1,64}$/.test(call.name)
      || !isRecord(call.arguments) || !jsonValue(call.arguments)) throw invalidResponse();
    ids.add(call.id);
    calls.push({ type: "toolCall", id: call.id, name: call.name, arguments: structuredClone(call.arguments) });
  }
  return calls;
}

export function accountFor(reply: ModelReply, inputEstimate: number, hasTools: boolean): Usage {
  if (!reply || typeof reply.content !== "string"
    || (reply.reasoning !== undefined && typeof reply.reasoning !== "string")
    || (reply.actualModel !== undefined && (typeof reply.actualModel !== "string"
      || !reply.actualModel.trim() || reply.actualModel.length > 256 || /[\x00-\x1f\x7f]/.test(reply.actualModel)))
    || (reply.toolCalls !== undefined && !Array.isArray(reply.toolCalls))
    || (reply.toolCalls?.length && (!hasTools || reply.toolCalls.length > 128))
    || (!reply.content.trim() && !reply.toolCalls?.length)) throw invalidResponse();

  if (reply.usage === undefined) {
    const output = reply.content + (reply.reasoning ?? "") + (reply.toolCalls ? JSON.stringify(reply.toolCalls) : "");
    return { inputTokens: inputEstimate, outputTokens: estimate(output), cacheReadTokens: 0, cacheWriteTokens: 0 };
  }
  if (!reply.usage) throw invalidResponse();
  const { inputTokens, outputTokens, cacheReadTokens, cacheWriteTokens } = reply.usage;
  if (![inputTokens, outputTokens, cacheReadTokens, cacheWriteTokens].every(n => Number.isSafeInteger(n) && n >= 0)
    || cacheReadTokens > inputTokens || cacheWriteTokens > inputTokens) throw invalidResponse();
  return { inputTokens, outputTokens, cacheReadTokens, cacheWriteTokens };
}

/** Pi requires a terminal stream event even for setup and transport errors. */
export function modelStream(generate: Generate, fail: (error: AgentError) => void): StreamFn {
  return (model, transcript, options) => {
    const stream = createAssistantMessageEventStream();
    const message = assistant(model);
    const text = { type: "text" as const, text: "" };
    let closed = false;
    const delta = (part: string) => {
      if (closed || options?.signal?.aborted || part === "") return;
      if (typeof part !== "string") throw invalidResponse();
      if (!text.text) {
        message.content.push(text);
        stream.push({ type: "text_start", partial: message, contentIndex: 0 });
      }
      text.text += part;
      stream.push({ type: "text_delta", partial: message, contentIndex: 0, delta: part });
    };

    async function produce() {
      stream.push({ type: "start", partial: message });
      const { reply, usage } = await generate(transcript, delta);
      if (!reply.content.startsWith(text.text)) throw invalidResponse();
      const calls = checkedCalls(reply);
      delta(reply.content.slice(text.text.length));
      closed = true;
      if (text.text) stream.push({ type: "text_end", partial: message, contentIndex: 0, content: text.text });

      // Reasoning is provider state for a tool continuation, never a public delta.
      if (calls.length && reply.reasoning !== undefined) message.content.push({ type: "thinking", thinking: reply.reasoning });
      for (const toolCall of calls) {
        const contentIndex = message.content.push(toolCall) - 1;
        stream.push({ type: "toolcall_start", partial: message, contentIndex });
        stream.push({ type: "toolcall_end", partial: message, contentIndex, toolCall });
      }
      if (reply.actualModel) message.responseModel = reply.actualModel;
      const { inputTokens, outputTokens, cacheReadTokens, cacheWriteTokens } = usage;
      message.usage = {
        ...message.usage, input: Math.max(0, inputTokens - cacheReadTokens - cacheWriteTokens),
        output: outputTokens, cacheRead: cacheReadTokens, cacheWrite: cacheWriteTokens,
        totalTokens: inputTokens + outputTokens,
      };
      message.stopReason = calls.length ? "toolUse" : "stop";
      stream.push({ type: "done", reason: message.stopReason, message });
    }

    void produce().catch(cause => {
      closed = true;
      const error = cause instanceof AgentError ? cause : new AgentError("MODEL_ERROR", "The model request failed.");
      fail(error);
      message.stopReason = error.code === "CANCELLED" ? "aborted" : "error";
      message.errorMessage = error.message;
      stream.push({ type: "error", reason: message.stopReason, error: message });
    });
    return stream;
  };
}
