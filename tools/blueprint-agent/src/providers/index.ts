import { AgentError, type ModelClient, type ModelRequest } from "../contracts.ts";
import { readReply } from "./wire.ts";

export interface ProviderConfig {
  provider: "deepseek" | "openai-compatible";
  /** Full Chat Completions URL, including the path. Never auto-discovered. */
  endpoint: string;
  model: string;
  stream?: boolean;
  tools?: boolean;
  thinking?: boolean;
  timeoutMs?: number;
  includeStreamUsage?: boolean;
  maxTokensField?: "max_tokens" | "max_completion_tokens";
}

function invalidConfig(): never {
  throw new AgentError("INVALID_CONFIG", "Check the provider endpoint, model, capabilities and credentials.");
}

function validate(config: ProviderConfig, key: string) {
  const { provider, endpoint, model, timeoutMs, maxTokensField } = config;
  if (provider !== "deepseek" && provider !== "openai-compatible") invalidConfig();
  if (typeof endpoint !== "string" || !/^https?:\/\/[^@/]+(?:\/|$)/i.test(endpoint)
    || /[\\?#\s\x00-\x1f\x7f]/.test(endpoint)) invalidConfig();
  const url = URL.parse(endpoint);
  if (!url || !url.hostname || url.username || url.password || url.port === "0") invalidConfig();
  const loopback = /^https?:\/\/(127\.0\.0\.1|\[::1\])(?::\d+)?(?:\/|$)/i.test(endpoint);
  if ((url.protocol !== "https:" || !key) && !loopback) invalidConfig();
  if (typeof key !== "string" || key.length > 1024 || (key && !/^[A-Za-z0-9._~+/-]+=*$/.test(key))) invalidConfig();
  if (typeof model !== "string" || !model || model.length > 256
    || model.trim() !== model || /[\x00-\x1f\x7f]/.test(model)) invalidConfig();
  if (key) {
    let decoded: string;
    try {
      decoded = decodeURIComponent(endpoint);
    } catch {
      return invalidConfig();
    }
    if (model.includes(key) || endpoint.includes(key) || decoded.includes(key)) invalidConfig();
  }
  if (timeoutMs !== undefined && (!Number.isSafeInteger(timeoutMs) || timeoutMs < 1 || timeoutMs > 2_147_483_647)) invalidConfig();
  for (const flag of [config.stream, config.tools, config.thinking, config.includeStreamUsage]) {
    if (flag !== undefined && typeof flag !== "boolean") invalidConfig();
  }
  if (provider !== "deepseek" && config.thinking !== undefined) invalidConfig();
  if (maxTokensField !== undefined && maxTokensField !== "max_tokens"
    && !(provider === "openai-compatible" && maxTokensField === "max_completion_tokens")) invalidConfig();
}

function payload(request: ModelRequest, config: ProviderConfig, includeReasoning: boolean): string {
  const { maxOutputTokens, messages, tools } = request;
  if (!Number.isSafeInteger(maxOutputTokens) || maxOutputTokens <= 0 || !messages.length) invalidConfig();
  if (config.tools === false && tools.length) invalidConfig();
  const stream = config.stream ?? true;
  return JSON.stringify({
    model: config.model,
    stream,
    [config.maxTokensField ?? "max_tokens"]: maxOutputTokens,
    stream_options: stream && config.includeStreamUsage !== false ? { include_usage: true } : undefined,
    thinking: config.thinking === undefined ? undefined : { type: config.thinking ? "enabled" : "disabled" },
    tools: tools.length ? tools.map(({ name, description, parameters }) => ({
      type: "function", function: { name, description, parameters },
    })) : undefined,
    messages: messages.map((msg) => {
      const { role, content } = msg;
      if (msg.role === "tool") return { role, content, tool_call_id: msg.toolCallId };
      if (msg.role !== "assistant") return { role, content };
      return {
        role, content,
        // Restored turns have no private reasoning. DeepSeek still expects the field with tools.
        reasoning_content: includeReasoning ? (msg.reasoning ?? "") : undefined,
        tool_calls: msg.toolCalls?.length ? msg.toolCalls.map((call) => ({
          id: call.id, type: "function",
          function: { name: call.name, arguments: JSON.stringify(call.arguments) },
        })) : undefined,
      };
    }),
  });
}

/** One authorized request per complete(). No redirects, retries, environment keys or fallback models. */
export function createModelClient(settings: ProviderConfig, apiKey = ""): ModelClient {
  const config = { ...settings };
  validate(config, apiKey);
  const { provider, model, endpoint, stream = true, timeoutMs = 120_000 } = config;
  const client: ModelClient = {
    provider, model, endpoint, remote: true, supportsTools: config.tools ?? true,
    async complete(request, signal, onDelta) {
      const timeout = new AbortController();
      const timer = setTimeout(() => timeout.abort(), timeoutMs);
      const stop = AbortSignal.any([signal, timeout.signal]);
      try {
        stop.throwIfAborted();
        const hasTools = request.tools.length > 0;
        const replay = provider === "deepseek" && config.thinking !== false && hasTools;
        const body = payload(request, config, replay);
        if (apiKey && body.includes(apiKey)) invalidConfig();
        const headers: Record<string, string> = {
          "Content-Type": "application/json",
          Accept: stream ? "text/event-stream" : "application/json",
        };
        if (apiKey) headers.Authorization = "Bearer " + apiKey;
        const response = await fetch(endpoint, { method: "POST", body, headers, signal: stop, redirect: "error" });
        if (!response.ok) {
          await response.body?.cancel();
          throw new AgentError("PROVIDER_ERROR", "Model request failed with HTTP " + response.status + ".");
        }
        const reply = await readReply(response, stream, replay, hasTools, apiKey, (delta) => {
          stop.throwIfAborted();
          onDelta(delta);
        });
        stop.throwIfAborted();
        return reply;
      } catch (error) {
        if (signal.aborted) throw new AgentError("CANCELLED", "Model request cancelled.");
        if (timeout.signal.aborted) throw new AgentError("TIMEOUT", "Model request timed out.");
        if (error instanceof AgentError && (!apiKey || (!error.message.includes(apiKey) && !error.code.includes(apiKey)))) {
          throw error;
        }
        throw new AgentError("PROVIDER_ERROR", "Model request failed. Check the endpoint and connection.");
      } finally {
        clearTimeout(timer);
      }
    },
  };
  return Object.freeze(client);
}
