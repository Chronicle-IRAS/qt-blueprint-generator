import { randomUUID } from "node:crypto";
import { createInterface, type Interface } from "node:readline/promises";
import { setImmediate } from "node:timers/promises";
import { AgentError, type RuntimeEvent } from "../contracts.ts";
import type { ProtocolHost } from "../protocol/index.ts";

type PromptHost = Pick<ProtocolHost, "create" | "resume" | "close" | "prompt" | "decide">;
type Question = (label: string, signal: AbortSignal) => Promise<string>;

/** Discard type-ahead, including any text to the right of the cursor. */
export function terminalQuestion(lines: Interface): Question {
  return async (label, signal) => {
    signal.throwIfAborted();
    if (lines.line) {
      lines.write(null, { ctrl: true, name: "e" }); // Move to the end before Ctrl+U.
      lines.write(null, { ctrl: true, name: "u" });
      if (lines.line) throw new AgentError("INPUT_ERROR", "Cannot clear the terminal input.");
    }
    return lines.question(label, { signal });
  };
}

// Keep terminal controls, fake prompts on new lines and bidi overrides inert.
function display(value: unknown) {
  return JSON.stringify(value).replace(/[\x7f-\x9f\u061c\u200e\u200f\u2028-\u202e\u2066-\u2069]/g,
    char => "\\u" + char.charCodeAt(0).toString(16).padStart(4, "0"));
}

/** One session per terminal. Each approval is valid only for its own task and digest. */
export async function conversation(host: PromptHost, resume: string | undefined,
  ask: Question, print: (line: string) => void, stop: AbortSignal) {
  const session = resume ? await host.resume(resume) : await host.create();
  const { sessionId, workspaceChanged } = session;
  try {
    print(display({ sessionId, workspaceChanged }));
    while (!stop.aborted) {
      const text = await ask("You (/exit to quit)> ", stop);
      if (stop.aborted || text === "/exit") break;
      if (!text.trim()) continue;
      const taskId = randomUUID();
      const task = new AbortController();
      const signal = AbortSignal.any([stop, task.signal]);
      let waiting = false;
      let estimated = false;

      function emit(event: RuntimeEvent) {
        if (signal.aborted) return;
        if (event.type === "usage.updated") {
          estimated = event.estimated === true;
        } else if (event.type === "tool.completed") {
          const result = event.result;
          const diff = !event.isError && result && typeof result === "object"
            && "diff" in result && typeof result.diff === "string" ? result.diff : undefined;
          print(display({ tool: event.name, failed: event.isError, diff }));
        } else if (event.type === "approval.required") {
          const { approvalId, digest, kind, mode, expiresAt, provider, model, endpoint } = event;
          const scope = event.scope as Record<string, unknown> | undefined;
          if (waiting || kind !== "remote" || !provider || !model || !endpoint ||
              (mode !== "ask" && mode !== "plan" && mode !== "agent") ||
              typeof expiresAt !== "number" || !Number.isSafeInteger(expiresAt) || expiresAt <= Date.now() ||
              !scope || typeof scope.contextTruncated !== "boolean" || typeof scope.pathsIncomplete !== "boolean" ||
              typeof approvalId !== "string" || typeof digest !== "string" || !/^[0-9a-f]{64}$/.test(digest) ||
              (event.sessionId !== undefined && event.sessionId !== sessionId) ||
              (event.taskId !== undefined && event.taskId !== taskId)) {
            task.abort();
            return;
          }
          waiting = true;
          print("Outbound request " + display({ provider, model, endpoint, mode, expiresAt, scope }));
          if (scope.contextTruncated || scope.pathsIncomplete || scope.omittedTools ||
              scope.omittedToolResults || scope.omittedPaths) {
            print("WARNING: Incomplete scope. Context or listed items may be missing. Press Enter to decline.");
          }
          // The approval digest includes a fresh ID, even for repeated identical requests.
          const confirmation = "yes " + digest.slice(0, 8);
          void ask("Send this request? Type " + confirmation + " to approve [no]> ", signal).then(answer => {
            if (signal.aborted) return;
            waiting = false;
            const approved = answer === confirmation && Date.now() < expiresAt;
            if (!host.decide({ sessionId, taskId, approvalId, digest, approved })) task.abort();
          }).catch(() => task.abort());
        }
      }

      try {
        const { text: reply, usage, actualModel, requests, steps } =
          await host.prompt({ sessionId, taskId, prompt: text, signal, emit });
        if (!signal.aborted) print("Assistant " + display({ text: reply, usage, estimated, actualModel, requests, steps }));
      } catch (error) {
        if (stop.aborted) break;
        if (!(error instanceof AgentError) || error.code !== "APPROVAL_REJECTED") throw error;
        print("Request declined.");
      } finally {
        // Cancel an unanswered question if the host timed out or ended the task.
        task.abort();
      }
    }
  } finally {
    await host.close(sessionId);
  }
}

/** Let Node stop the pending Windows ConPTY read before close restores cooked mode. */
export async function closeTerminal(lines: Interface) {
  lines.pause();
  await setImmediate();
  lines.close();
}

export async function prompt(host: PromptHost, resume?: string) {
  const lines = createInterface({ input: process.stdin, output: process.stderr, historySize: 0 });
  const stop = new AbortController();
  const cancel = () => stop.abort();
  lines.once("close", cancel);
  lines.once("SIGINT", cancel);
  process.once("SIGINT", cancel);
  try {
    await conversation(host, resume, terminalQuestion(lines),
      line => process.stdout.write(line + "\n"), stop.signal);
  } catch (error) {
    if (!stop.signal.aborted) throw error;
  } finally {
    try { await closeTerminal(lines); }
    finally { process.off("SIGINT", cancel); }
  }
}
