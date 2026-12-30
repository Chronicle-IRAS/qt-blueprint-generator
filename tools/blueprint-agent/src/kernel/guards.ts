import { AgentError, type Arguments } from "../contracts.ts";

/** Await even a non-cooperative adapter only until cancellation. Its late rejection stays handled. */
export async function interruptible<T>(signal: AbortSignal, invoke: () => Promise<T>): Promise<T> {
  signal.throwIfAborted();
  let cancel!: () => void;
  const interrupted = new Promise<never>((_, reject) => {
    cancel = () => reject(signal.reason);
  });
  signal.addEventListener("abort", cancel, { once: true });
  try {
    const work = Promise.resolve().then(() => {
      signal.throwIfAborted();
      return invoke();
    });
    const result = await Promise.race([work, interrupted]);
    signal.throwIfAborted();
    return result;
  } finally {
    signal.removeEventListener("abort", cancel);
  }
}

/** Lock the exact JSON value inspected by the permission gate until dispatch. */
export function freeze<T>(value: T): T {
  if (value && typeof value === "object" && !Object.isFrozen(value)) {
    Object.freeze(value);
    for (const item of Object.values(value)) freeze(item);
  }
  return value;
}

export function isRecord(value: unknown): value is Arguments {
  return !!value && typeof value === "object" && !Array.isArray(value)
    && (Object.getPrototypeOf(value) === Object.prototype || Object.getPrototypeOf(value) === null);
}

export function invalidResponse(): AgentError {
  return new AgentError("INVALID_MODEL_RESPONSE", "The model returned a malformed or inconsistent response.");
}
