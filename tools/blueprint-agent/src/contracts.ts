/** The runtime never accepts a key, filesystem root, or permission from model output. */
export class AgentError extends Error {
  readonly code: string;
  constructor(code: string, message: string) {
    super(message);
    this.name = "AgentError";
    this.code = code;
  }
}

export type Mode = "ask" | "plan" | "agent";
export type Arguments = Record<string, unknown>;
export interface ToolCall { id: string; name: string; arguments: Arguments }
export interface ToolSpec { name: string; description: string; parameters: Arguments }
export interface TaskContext { sessionId: string; taskId: string; signal: AbortSignal }
export interface Tool extends ToolSpec {
  access: "read" | "propose";
  execute(args: Arguments, context: TaskContext): Promise<unknown>;
}

export interface Turn { user: string; assistant: string }
export interface Usage {
  inputTokens: number;
  outputTokens: number;
  cacheReadTokens: number;
  cacheWriteTokens: number;
}
export type ModelMessage =
  | { role: "system" | "user"; content: string }
  | { role: "assistant"; content: string; toolCalls?: ToolCall[]; reasoning?: string }
  | { role: "tool"; content: string; toolCallId: string; name: string };
export interface ModelRequest {
  messages: ModelMessage[];
  tools: ToolSpec[];
  maxOutputTokens: number;
}
export interface ModelReply {
  content: string;
  toolCalls?: ToolCall[];
  /** Only replay within the current task. Never display or persist. */
  reasoning?: string;
  actualModel?: string;
  usage?: Usage;
}
export interface ModelClient {
  readonly provider: string;
  readonly model: string;
  readonly endpoint: string;
  readonly remote: boolean;
  readonly supportsTools?: boolean;
  complete(request: ModelRequest, signal: AbortSignal, onDelta: (text: string) => void): Promise<ModelReply>;
}
export type Action =
  | { kind: "read" | "propose"; tool: string; args: Arguments }
  | { kind: "remote"; provider: string; model: string; endpoint: string; request: ModelRequest };
export type RuntimeEvent = {
  type: "agent.started" | "message.delta" | "tool.started" | "tool.completed" |
    "usage.updated" | "agent.completed" | "agent.cancelled" | "agent.failed" | "approval.required";
  [key: string]: unknown;
};
export interface Limits {
  maxRequests: number;
  maxSteps: number;
  maxTokens: number;
  maxOutputTokens: number;
  maxRepeat: number;
  timeoutMs: number;
  maxContextChars: number;
}
export interface RuntimeOptions {
  client: ModelClient;
  tools?: Tool[];
  limits?: Partial<Limits>;
  /** Required for all tools and for every remote request. */
  authorize?: (ctx: TaskContext, action: Action) => Promise<void>;
  /** Re-evaluated before each model request. Contents are untrusted data. */
  context?: (ctx: TaskContext) => Promise<string>;
}
export interface PromptOptions {
  sessionId: string;
  taskId: string;
  prompt: string;
  history?: Turn[];
  signal?: AbortSignal;
  emit?: (event: RuntimeEvent) => void;
}
export interface RunResult {
  text: string;
  usage: Usage;
  requests: number;
  steps: number;
  actualModel?: string;
}
