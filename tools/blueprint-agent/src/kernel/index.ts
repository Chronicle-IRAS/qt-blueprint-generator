import { runAgentLoop, type AgentEvent } from "@earendil-works/pi-agent-core";
import { contentText, type Api, type Model } from "@earendil-works/pi-ai";
import { AgentError, type Limits, type ModelClient, type ModelRequest, type RunResult, type RuntimeEvent,
  type RuntimeOptions, type TaskContext, type Turn, type Usage } from "../contracts.ts";
import { interruptible, invalidResponse } from "./guards.ts";
import { accountFor, modelStream } from "./stream.ts";
import { bindTools, registerTools } from "./tools.ts";
import { initialMessages, makeRequest, minimumContinuation } from "./transcript.ts";

/** Pi owns the turn loop and transcript. Only neutral data leaves this module. */
export class PiKernel {
  readonly #client: ModelClient;
  readonly #model: Model<Api>;
  readonly #remote: boolean;
  readonly #supportsTools: boolean;
  readonly #tools: ReturnType<typeof registerTools>;
  readonly #limits: Limits;
  readonly #authorize: RuntimeOptions["authorize"];
  readonly #context: RuntimeOptions["context"];

  constructor(options: RuntimeOptions, limits: Limits) {
    const { client } = options;
    if (!client || typeof client.remote !== "boolean" || typeof client.provider !== "string" || !client.provider.trim()
      || typeof client.model !== "string" || !client.model.trim()
      || typeof client.endpoint !== "string" || typeof client.complete !== "function") {
      throw new AgentError("INVALID_PARAMS", "A configured model client is required.");
    }
    this.#client = client;
    this.#remote = client.remote;
    this.#supportsTools = client.supportsTools !== false;
    this.#model = {
      id: client.model, name: client.model, api: "blueprint", provider: client.provider, baseUrl: client.endpoint,
      input: ["text"], reasoning: true, contextWindow: limits.maxTokens, maxTokens: limits.maxOutputTokens,
      cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0 },
    };
    this.#limits = limits;
    this.#tools = registerTools(this.#supportsTools ? options.tools ?? [] : []);
    this.#authorize = options.authorize;
    this.#context = options.context;
  }

  #verifyClient() {
    const client = this.#client;
    if (client.remote !== this.#remote || client.provider !== this.#model.provider
      || client.model !== this.#model.id || client.endpoint !== this.#model.baseUrl
      || (client.supportsTools !== false) !== this.#supportsTools) {
      throw new AgentError("MODEL_CHANGED", "The model configuration changed. Start a new runtime.");
    }
  }

  async run(task: TaskContext, prompt: string, history: Turn[], emit: (event: RuntimeEvent) => void): Promise<RunResult> {
    const limits = this.#limits;
    const { signal } = task;
    const { id: model, provider, baseUrl: endpoint } = this.#model;
    const tools = bindTools(this.#tools, task, limits, this.#authorize, emit);
    const usage: Usage = { inputTokens: 0, outputTokens: 0, cacheReadTokens: 0, cacheWriteTokens: 0 };
    let requests = 0;
    let estimated = false;
    let actualModel: string | undefined;
    let text = "";
    let failure: AgentError | undefined;
    let dispatched: ModelRequest;
    const remaining = () => limits.maxTokens - usage.inputTokens - usage.outputTokens;

    const stream = modelStream(async (transcript, delta) => {
      signal.throwIfAborted();
      this.#verifyClient();
      if (requests >= limits.maxRequests) throw new AgentError("REQUEST_BUDGET", "Request budget exhausted.");
      const inject = this.#context;
      let data = "";
      if (inject) {
        try {
          data = await interruptible(signal, () => inject(task));
        } catch (cause) {
          if (cause instanceof AgentError) throw cause;
          throw new AgentError("CONTEXT_ERROR", "Project context could not be loaded.");
        }
      }
      if (typeof data !== "string") throw new AgentError("INVALID_CONTEXT", "Project context must be text.");
      const { request, inputEstimate } = makeRequest(transcript, data, limits, remaining());
      const authorize = this.#authorize;
      if (this.#remote) {
        if (!authorize) throw new AgentError("PERMISSION_DENIED", "Remote requests require authorization.");
        const action = Object.freeze({ kind: "remote" as const, provider, model, endpoint, request });
        try {
          await interruptible(signal, () => authorize(task, action));
        } catch (cause) {
          if (cause instanceof AgentError) throw cause;
          throw new AgentError("PERMISSION_DENIED", "Remote request denied.");
        }
      }
      const reply = await interruptible(signal, () => {
        this.#verifyClient();
        requests++;
        return this.#client.complete(request, signal, delta);
      });
      const cost = accountFor(reply, inputEstimate, request.tools.length > 0);
      estimated ||= reply.usage === undefined;
      dispatched = request;
      return { reply, usage: cost };
    }, error => { failure = error; });

    const onEvent = (event: AgentEvent) => {
      if (event.type === "agent_start") emit({ type: "agent.started", provider, model });
      if (event.type === "tool_execution_start" || event.type === "tool_execution_end") tools.onToolEvent(event);
      signal.throwIfAborted();
      if (event.type === "message_update" && event.assistantMessageEvent.type === "text_delta") {
        emit({ type: "message.delta", text: event.assistantMessageEvent.delta });
      }
      if (event.type !== "message_end" || event.message.role !== "assistant" || failure) return;
      const message = event.message;
      actualModel = message.responseModel;
      usage.inputTokens += message.usage.totalTokens - message.usage.output;
      usage.outputTokens += message.usage.output;
      usage.cacheReadTokens += message.usage.cacheRead;
      usage.cacheWriteTokens += message.usage.cacheWrite;
      emit({ type: "usage.updated", usage: { ...usage }, requests, steps: tools.steps, model, estimated,
        ...(actualModel ? { actualModel } : {}) });

      // Enforce actual usage before Pi can start a tool batch or another request.
      if (remaining() < 0 || message.usage.output > dispatched.maxOutputTokens
        || (message.stopReason === "toolUse" && remaining() <= minimumContinuation(dispatched, prompt, message))) {
        throw new AgentError("TOKEN_BUDGET", "Token budget exhausted.");
      }
      if (message.stopReason === "toolUse" && requests >= limits.maxRequests) {
        throw new AgentError("REQUEST_BUDGET", "No request remains for tool results.");
      }
      if (message.stopReason === "stop") text = contentText(message.content, "");
    };

    await runAgentLoop(
      [{ role: "user", content: prompt, timestamp: Date.now() }],
      { messages: initialMessages(history, this.#model, limits.maxContextChars), tools: tools.tools },
      {
        model: this.#model,
        // Pi appends the live partial assistant to its context on stream start.
        // An async context provider must see the preceding transcript only.
        convertToLlm: messages => messages.slice(),
        toolExecution: "sequential",
        beforeToolCall: tools.beforeToolCall,
        missingToolError: () => "UNKNOWN_TOOL",
      },
      onEvent, signal, stream,
    );
    if (failure) throw failure;
    if (!text) throw invalidResponse();
    return { text, usage, requests, steps: tools.steps, ...(actualModel ? { actualModel } : {}) };
  }
}
