import { Ajv, type ValidateFunction } from "ajv";
import type { AgentEvent, AgentLoopConfig, AgentTool, AgentToolResult } from "@earendil-works/pi-agent-core";
import { contentText, type ToolResultMessage } from "@earendil-works/pi-ai";
import { AgentError, type Arguments, type Limits, type RuntimeEvent, type RuntimeOptions,
  type TaskContext, type Tool } from "../contracts.ts";
import { freeze, interruptible, isRecord } from "./guards.ts";

const MAX_RESULT_BYTES = 128 * 1024;
type Registered = Tool & { validate: ValidateFunction<Arguments> };

export function registerTools(tools: Tool[]): ReadonlyMap<string, Registered> {
  const registry = new Map<string, Registered>();
  if (!tools.length) return registry;
  const ajv = new Ajv({ strict: true, ownProperties: true, coerceTypes: false, logger: false });
  for (const tool of tools) {
    if (typeof tool?.name !== "string" || !/^[\w-]{1,64}$/.test(tool.name) || registry.has(tool.name)
      || (tool.access !== "read" && tool.access !== "propose") || typeof tool.execute !== "function"
      || typeof tool.description !== "string" || !isRecord(tool.parameters) || tool.parameters.type !== "object") {
      throw new AgentError("INVALID_TOOL", "Invalid or duplicate tool registration.");
    }
    try {
      const parameters = freeze(structuredClone(tool.parameters));
      const validate = ajv.compile<Arguments>(parameters);
      if ("$async" in validate) throw new Error();
      registry.set(tool.name, {
        name: tool.name, description: tool.description, access: tool.access,
        parameters, validate, execute: tool.execute.bind(tool),
      });
    } catch {
      throw new AgentError("INVALID_TOOL", "Invalid tool schema.");
    }
  }
  return registry;
}

function failure(code: string, message: string) {
  const result = { error: { code, message } };
  if (Buffer.byteLength(JSON.stringify(result)) > MAX_RESULT_BYTES) {
    return { error: { code: "TOOL_RESULT_LIMIT", message: "Tool error exceeded the size limit." } };
  }
  return result;
}

function outcome(value: unknown, isError: boolean): AgentToolResult {
  return { isError, content: [{ type: "text", text: JSON.stringify({ untrustedToolResult: value }) }], details: true };
}

// Pi's native validation errors include raw arguments. Only our own tool
// envelopes and these fixed errors may cross the model and event boundaries.
function envelope({ content, details }: Pick<ToolResultMessage, "content" | "details">): string {
  const text = contentText(content);
  if (details === true) return text;
  const invalid = text === "UNKNOWN_TOOL"
    ? failure("UNKNOWN_TOOL", "No such tool was advertised.")
    : failure("INVALID_TOOL_ARGUMENTS", "Arguments do not match the advertised schema.");
  return JSON.stringify({ untrustedToolResult: invalid });
}

export function toolContent(message: ToolResultMessage): string {
  return envelope(message);
}

function fingerprint(name: string, args: Arguments): string {
  return name + ":" + JSON.stringify(args, (_key, value: unknown) => {
    if (!isRecord(value)) return value;
    return Object.fromEntries(Object.keys(value).sort().map(key => [key, value[key]]));
  });
}

export function bindTools(
  registry: ReadonlyMap<string, Registered>, task: TaskContext, limits: Limits,
  authorize: RuntimeOptions["authorize"], emit: (event: RuntimeEvent) => void,
) {
  const attempts = new Map<string, number>();
  let steps = 0;
  let blocked: AgentError | undefined;

  const tools: AgentTool[] = Array.from(registry.values(), tool => ({
    name: tool.name,
    label: tool.name,
    description: tool.description,
    parameters: tool.parameters,
    // Pi 1.12 coalesces and coerces argument types by default. Validate the
    // exact untrusted input first, before Pi or an approval can normalize it.
    prepareArguments(raw: unknown) {
      if (!tool.validate(raw)) throw new Error("INVALID_TOOL_ARGUMENTS");
      return raw;
    },
    async execute(_id, args) {
      task.signal.throwIfAborted();
      if (blocked || !isRecord(args)) throw new Error("TOOL_BLOCKED");
      try {
        const value = await interruptible(task.signal, () => tool.execute(args, task));
        const json = JSON.stringify(value);
        if (!json || Buffer.byteLength(json) > MAX_RESULT_BYTES) {
          return outcome(failure("TOOL_RESULT_LIMIT", "Request a smaller tool result."), true);
        }
        return outcome(JSON.parse(json), false);
      } catch (cause) {
        const error = cause instanceof AgentError ? cause : new AgentError("TOOL_ERROR", "Tool execution failed.");
        return outcome(failure(error.code, error.message), true);
      }
    },
  }));

  const beforeToolCall: NonNullable<AgentLoopConfig["beforeToolCall"]> = async ({ toolCall, args }) => {
    const tool = registry.get(toolCall.name);
    try {
      if (!authorize || !tool || !isRecord(args)) throw new AgentError("PERMISSION_DENIED", "Tool access requires authorization.");
      const action = freeze({ kind: tool.access, tool: tool.name, args });
      await interruptible(task.signal, () => authorize(task, action));
      return undefined;
    } catch (cause) {
      blocked = cause instanceof AgentError ? cause : new AgentError("PERMISSION_DENIED", "Tool access denied.");
      return { block: true, reason: "TOOL_BLOCKED", terminate: true };
    }
  };

  function onToolEvent(event: Extract<AgentEvent, { type: "tool_execution_start" | "tool_execution_end" }>) {
    const { toolName: name, toolCallId: callId } = event;
    if (event.type === "tool_execution_start") {
      task.signal.throwIfAborted();
      if (steps >= limits.maxSteps) throw new AgentError("MAX_STEPS", "Tool step limit reached.");
      const key = fingerprint(name, event.args);
      const count = (attempts.get(key) ?? 0) + 1;
      if (count > limits.maxRepeat) throw new AgentError("REPEATED_TOOL", "Repeated tool call limit reached.");
      attempts.set(key, count);
      steps++;
      emit({ type: "tool.started", name, callId });
      // A synchronous observer can cancel on tool.started, before Pi reaches
      // the hook which normally produces the matching tool_execution_end.
      if (task.signal.aborted) {
        const error = task.signal.reason;
        emit({ type: "tool.completed", name, callId, isError: true, result: failure(error.code, error.message) });
        throw error;
      }
      return;
    }
    const error = task.signal.aborted ? task.signal.reason : blocked;
    const result = error ? failure(error.code, error.message) : JSON.parse(envelope(event.result)).untrustedToolResult;
    emit({ type: "tool.completed", name, callId, isError: !!error || event.isError, result });
    // Pi converts thrown hook/tool errors into recoverable messages. Terminate
    // outside the hook, before a second call in this same response can start.
    if (error) throw error;
  }

  return { tools, beforeToolCall, onToolEvent, get steps() { return steps; } };
}
