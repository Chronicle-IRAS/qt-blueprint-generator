import { isAbsolute } from "node:path";
import { AgentError, type Limits, type Mode } from "../contracts.ts";
import type { ProviderConfig } from "../providers/index.ts";

export const help = `Blueprint Agent
  inspect --workspace DIR
  serve   --workspace DIR [options]
  prompt  --workspace DIR --provider NAME --endpoint URL --model NAME [options]

inspect prints a local project summary. serve speaks JSON-RPC over stdio.
Without a provider, serve allows offline sessions only. prompt needs a terminal.
DIR must be an absolute local path. Type /exit to leave an interactive session.
To approve, type the displayed yes and request code. Enter alone declines.

Session
  --sessions DIR                 Private directory outside the workspace
  --mode ask|plan|agent          Default plan
  --resume ID                    Restore a session in prompt

Model (explicit approval for every request, including loopback)
  --provider openai-compatible|deepseek
  --endpoint URL                 Full HTTPS Chat Completions URL
  --model NAME                   Requested model
  --stream on|off                Default on
  --tools on|off                 Default on
  --stream-usage on|off          Default on when streaming
  --thinking on|off              DeepSeek only, otherwise provider default
  --max-tokens-field max_tokens|max_completion_tokens

Limits (positive decimal integers per task)
  --max-requests N    --max-steps N          --max-repeat N
  --max-tokens N      --max-output-tokens N  --max-context-chars N
  --timeout-ms N

Only BLUEPRINT_AGENT_API_KEY supplies a credential. No key flags.
Use a keyless 127.0.0.1 or [::1] endpoint for local tests.
`;

interface Options {
  command: "inspect" | "serve" | "prompt";
  workspace: string;
  sessions?: string;
  resume?: string;
  mode: Mode;
  limits: Partial<Limits>;
  provider?: ProviderConfig;
}

const limitNames = {
  "--max-requests": "maxRequests", "--max-steps": "maxSteps", "--max-repeat": "maxRepeat",
  "--max-tokens": "maxTokens", "--max-output-tokens": "maxOutputTokens",
  "--max-context-chars": "maxContextChars", "--timeout-ms": "timeoutMs",
} as const;

function invalid(): never {
  // Neither offending flags nor values are safe to echo.
  throw new AgentError("INVALID_ARGUMENT", "Check the command and options with --help.");
}

/** Parse before accessing any credentials. Only exact, unique flag/value pairs are accepted. */
export function options([command, ...args]: string[]): Options {
  if (command !== "serve" && command !== "prompt" && command !== "inspect") invalid();
  const flags = new Map<string, string>();
  for (let i = 0; i < args.length; i += 2) {
    const name = args[i], value = args[i + 1];
    if (flags.has(name) || !value || value.startsWith("-")) invalid();
    flags.set(name, value);
  }

  function take(name: string) {
    const value = flags.get(name);
    flags.delete(name);
    return value;
  }
  function toggle(name: string) {
    const value = take(name);
    if (value === undefined) return;
    if (value !== "on" && value !== "off") invalid();
    return value === "on";
  }

  const workspace = take("--workspace");
  if (!workspace || !isAbsolute(workspace)) invalid();
  if (command === "inspect" && flags.size) invalid();
  const sessions = take("--sessions");
  if (sessions && !isAbsolute(sessions)) invalid();
  const resume = command === "prompt" ? take("--resume") : undefined;
  const mode = take("--mode") ?? "plan";
  if (mode !== "ask" && mode !== "plan" && mode !== "agent") invalid();

  const limits: Partial<Limits> = {};
  for (const [flag, key] of Object.entries(limitNames)) {
    const value = take(flag);
    if (value === undefined) continue;
    if (!/^[1-9]\d*$/.test(value) || !Number.isSafeInteger(Number(value))) invalid();
    if (key === "timeoutMs" && Number(value) > 2_147_483_647) invalid();
    limits[key] = Number(value);
  }

  let provider: ProviderConfig | undefined;
  const name = take("--provider");
  if (name) {
    const endpoint = take("--endpoint"), model = take("--model");
    const maxTokensField = take("--max-tokens-field");
    if ((name !== "openai-compatible" && name !== "deepseek") || !endpoint || !model) invalid();
    if (maxTokensField !== undefined && maxTokensField !== "max_tokens" && maxTokensField !== "max_completion_tokens") invalid();
    provider = {
      provider: name, endpoint, model, maxTokensField, timeoutMs: limits.timeoutMs,
      stream: toggle("--stream"), tools: toggle("--tools"), includeStreamUsage: toggle("--stream-usage"),
      thinking: name === "deepseek" ? toggle("--thinking") : undefined,
    };
  }
  if (flags.size || (command === "prompt" && !provider)) invalid();
  return { command, workspace, sessions, mode, limits, provider, resume };
}
