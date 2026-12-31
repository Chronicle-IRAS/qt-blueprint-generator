import { diff } from "node:util";
import { AgentError } from "../contracts.ts";

const CONTEXT = 3;
const MAX_DIFF_BYTES = 64 * 1024;

function lines(text: string): string[] {
  return text ? text.split(/(?<=\n)/) : [];
}

function range(offset: number, count: number): string {
  return `${count === 0 ? offset : offset + 1},${count}`;
}

/** A complete preview. Preserve CRLF and distinguish a missing final newline. */
export function unifiedDiff(path: string, before: string, after: string): string {
  const a = lines(before);
  const b = lines(after);
  const common = Math.min(a.length, b.length);
  let head = 0;
  let tail = 0;
  while (head < common && a[head] === b[head]) head++;
  while (tail < common - head && a.at(-tail - 1) === b.at(-tail - 1)) tail++;

  // Bound the worst-case work of Myers' algorithm even for files of tiny lines.
  if (a.length + b.length - 2 * (head + tail) > 2048)
    throw new AgentError("PROPOSAL_LIMIT", "The change spans too many lines for a safe preview.");
  const start = Math.max(head - CONTEXT, 0);
  const skip = Math.max(tail - CONTEXT, 0);
  const rows = diff(a.slice(start, a.length - skip), b.slice(start, b.length - skip));
  const hunks: { first: number; end: number }[] = [];
  for (const [i, [op]] of rows.entries()) {
    if (op === 0) continue;
    const first = Math.max(0, i - CONTEXT);
    const end = Math.min(rows.length, i + CONTEXT + 1);
    const last = hunks.at(-1);
    if (last && last.end >= first) last.end = end;
    else hunks.push({ first, end });
  }

  let output = `--- a/${path}\n+++ b/${path}\n`;
  let oldOffset = start;
  let newOffset = start;
  let cursor = 0;
  for (const { first, end } of hunks) {
    oldOffset += first - cursor;
    newOffset += first - cursor;
    let oldCount = 0;
    let newCount = 0;
    let body = "";
    for (const [op, line] of rows.slice(first, end)) {
      // In node:util.diff(actual, expected), +1 denotes actual-only data.
      if (op !== -1) oldCount++;
      if (op !== 1) newCount++;
      body += (op === 1 ? "-" : op === -1 ? "+" : " ") + line;
      if (!line.endsWith("\n")) body += "\n\\ No newline at end of file\n";
    }
    output += `@@ -${range(oldOffset, oldCount)} +${range(newOffset, newCount)} @@\n${body}`;
    oldOffset += oldCount;
    newOffset += newCount;
    cursor = end;
  }
  if (Buffer.byteLength(output) > MAX_DIFF_BYTES)
    throw new AgentError("PROPOSAL_LIMIT", "The complete preview exceeds 64 KiB.");
  return output;
}
