import { AgentError, type Limits, type PromptOptions, type RunResult, type RuntimeEvent, type RuntimeOptions } from "./contracts.ts";
import { PiKernel } from "./kernel/index.ts";

export const DEFAULT_LIMITS: Readonly<Limits> = Object.freeze({
  maxRequests: 12,
  maxSteps: 24,
  maxTokens: 65_536,
  maxOutputTokens: 4_096,
  maxRepeat: 3,
  timeoutMs: 120_000,
  maxContextChars: 96_000,
});

function limitsFor(overrides: Partial<Limits> = {}): Limits {
  const limits = { ...DEFAULT_LIMITS, ...overrides };
  for (const [name, value] of Object.entries(limits)) {
    if (!Object.hasOwn(DEFAULT_LIMITS, name) || !Number.isSafeInteger(value) || value < 1) {
      throw new AgentError("INVALID_PARAMS", "Limits must be positive safe integers.");
    }
  }
  if (limits.timeoutMs > 2_147_483_647) throw new AgentError("INVALID_PARAMS", "Timeout exceeds the timer range.");
  return Object.freeze(limits);
}

function cancelled(): AgentError {
  return new AgentError("CANCELLED", "Task cancelled.");
}

/** One in-flight task. The host owns session history and supplies complete prior turns. */
export class BlueprintRuntime {
  readonly #kernel: PiKernel;
  readonly #limits: Limits;
  #active: { id: string; controller: AbortController } | undefined;
  #disposed = false;

  constructor(options: RuntimeOptions) {
    this.#limits = limitsFor(options.limits);
    this.#kernel = new PiKernel(options, this.#limits);
  }

  async prompt(input: PromptOptions): Promise<RunResult> {
    if (this.#disposed) throw new AgentError("DISPOSED", "The runtime has been disposed.");
    if (this.#active) throw new AgentError("BUSY", "Another task is running.");
    const { sessionId, taskId, prompt, history = [], emit, signal } = input;
    if (![sessionId, taskId, prompt].every(value => typeof value === "string" && value.trim())
      || !Array.isArray(history) || history.some(turn =>
        typeof turn?.user !== "string" || typeof turn.assistant !== "string")) {
      throw new AgentError("INVALID_PARAMS", "A session, task, nonempty prompt and valid turn history are required.");
    }

    const controller = new AbortController();
    const task = Object.freeze({ sessionId, taskId, signal: controller.signal });
    const cancel = () => controller.abort(cancelled());
    const notify = (event: RuntimeEvent) => {
      try {
        emit?.({ ...event, sessionId, taskId });
      } catch {
        controller.abort(new AgentError("EVENT_ERROR", "Runtime event delivery failed."));
      }
    };
    this.#active = { id: taskId, controller };
    const timer = setTimeout(() => controller.abort(new AgentError("TIMEOUT", "Task deadline exceeded.")),
      this.#limits.timeoutMs);
    if (signal?.aborted) cancel();
    else signal?.addEventListener("abort", cancel, { once: true });

    let result: RunResult;
    try {
      result = await this.#kernel.run(task, prompt, history, notify);
      task.signal.throwIfAborted();
    } catch (cause) {
      const reason: unknown = task.signal.aborted ? task.signal.reason : cause;
      const error = reason instanceof AgentError ? reason : new AgentError("RUNTIME_ERROR", "Agent execution failed.");
      this.#active = undefined;
      notify({
        type: error.code === "CANCELLED" ? "agent.cancelled" : "agent.failed",
        error: { code: error.code, message: error.message },
      });
      throw error;
    } finally {
      clearTimeout(timer);
      signal?.removeEventListener("abort", cancel);
    }
    this.#active = undefined;
    notify({ type: "agent.completed", ...result, usage: { ...result.usage } });
    return result;
  }

  cancel(taskId: string): boolean {
    const current = this.#active;
    if (!current || current.id !== taskId || current.controller.signal.aborted) return false;
    current.controller.abort(cancelled());
    return true;
  }

  dispose(): void {
    this.#disposed = true;
    this.#active?.controller.abort(cancelled());
  }
}
