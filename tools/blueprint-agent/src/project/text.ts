import { AgentError, type Arguments } from "../contracts.ts";
import { MAX_FILE_BYTES, MAX_FILES, type Workspace, type WorkspaceFile } from "../workspace/index.ts";
import { isManifest } from "./layout.ts";

function invalid(): never {
  throw new AgentError("INVALID_ARGUMENTS", "Invalid query, range or page. Check the tool parameters.");
}

function integer(value: unknown, fallback: number, min: number, max: number): number {
  if (value === undefined) return fallback;
  if (typeof value !== "number" || !Number.isInteger(value) || value < min || value > max) invalid();
  return value;
}

function query(args: Arguments): string {
  const value = args.query;
  if (typeof value !== "string" || !value.length || value.length > 128 || /[\r\n\ud800-\udfff]/u.test(value)) invalid();
  return value;
}

function starts(text: string): number[] {
  const result = [0];
  for (const eol of text.matchAll(/\r\n?|\n/g)) {
    const start = eol.index + eol[0].length;
    if (start < text.length) result.push(start);
  }
  return result;
}

function splitsPair(text: string, at: number): boolean {
  return /[\udc00-\udfff]/.test(text.charAt(at)) || (text[at] === "\n" && text[at - 1] === "\r");
}

/** Preserve exact line endings for proposal preimages. All cursor values
 * are 1-based, in JS UTF-16 units. A single very long line is pageable. */
export function readPage(file: WorkspaceFile, args: Arguments) {
  if (args.expectedSha256 !== undefined && args.expectedSha256 !== file.sha256)
    throw new AgentError("STALE_FILE", "File changed. Read the current file before continuing.");
  const { path, text, bytes, sha256 } = file;
  const lines = starts(text);
  const startLine = integer(args.startLine, 1, 1, lines.length);
  const startColumn = integer(args.startColumn, 1, 1, MAX_FILE_BYTES);
  const count = integer(args.lineCount, 120, 1, 200);
  const start = lines[startLine - 1] + startColumn - 1;
  if ((text.length && start >= (lines[startLine] ?? text.length)) || (!text.length && start) || splitsPair(text, start))
    invalid();

  let endLine = Math.min(lines.length, startLine + count - 1);
  let end = Math.min(lines[endLine] ?? text.length, start + 6000);
  if (splitsPair(text, end)) end--;
  while (endLine > startLine && lines[endLine - 1] >= end) endLine--;
  const nextLine = lines[endLine] === end ? endLine + 1 : endLine;
  const truncated = end < text.length;
  return {
    untrusted: true, path, sha256, bytes, startLine, startColumn, endLine,
    text: text.slice(start, end), truncated,
    ...(truncated ? { nextLine, nextColumn: end - lines[nextLine - 1] + 1 } : {}),
  };
}

export async function list(workspace: Workspace, args: Arguments, signal: AbortSignal, search: boolean) {
  const term = search ? query(args).toLowerCase() : "";
  const offset = integer(args.offset, 0, 0, MAX_FILES);
  const limit = integer(args.limit, 50, 1, 100);
  const paths = (await workspace.list(signal)).filter(path => !term || path.toLowerCase().includes(term));
  const files: string[] = [];
  let available = 6000;
  for (const path of paths.slice(offset, offset + limit)) {
    available -= JSON.stringify(path).length + 1;
    if (available < 0) break;
    files.push(path);
  }
  const next = offset + files.length;
  const truncated = next < paths.length;
  return { untrusted: true, files, total: paths.length, truncated, ...(truncated ? { nextOffset: next } : {}) };
}

function excerpt(text: string, column: number, length: number): string {
  let begin = Math.max(0, column - 60);
  let end = Math.min(text.length, column + length + 60);
  if (splitsPair(text, begin)) begin--;
  if (splitsPair(text, end)) end++;
  return text.slice(begin, end);
}

// File offset + line cursor permit bounded continuation even if a single file
// exhausts the result limit. No regex, shell command or path from file text.
export async function searchContent(workspace: Workspace, args: Arguments, signal: AbortSignal) {
  const term = query(args);
  const offset = integer(args.offset, 0, 0, MAX_FILES);
  const startLine = integer(args.startLine, 1, 1, MAX_FILE_BYTES);
  const limit = integer(args.limit, 16, 1, 40);
  const entries = (await workspace.inventory(signal)).filter(entry => !isManifest(entry.path));
  const matches: { path: string; line: number; column: number; excerpt: string }[] = [];
  let available = 6000;
  let readBytes = 0;
  let skipped = 0;
  const more = (nextOffset: number, nextLine: number) =>
    ({ untrusted: true, matches, skipped, truncated: true, nextOffset, nextLine });

  for (let i = offset; i < entries.length; i++) {
    const { path, bytes } = entries[i];
    if (i - offset >= 64 || readBytes + bytes > 1024 * 1024) return more(i, 1);
    readBytes += bytes;
    let file: WorkspaceFile;
    try {
      file = await workspace.read(path, signal);
    } catch (error) {
      if (!(error instanceof AgentError &&
          ["SENSITIVE_FILE", "ENCODING_INVALID", "FILE_TOO_LARGE"].includes(error.code))) throw error;
      skipped++;
      continue;
    }
    if (file.identity !== entries[i].identity || file.bytes !== bytes || file.modified !== entries[i].modified)
      throw new AgentError("STALE_FILE", "A file changed while searching. Repeat the search.");
    const lines = file.text.split(/\r\n?|\n/);
    for (let n = i === offset ? startLine - 1 : 0; n < lines.length; n++) {
      const index = lines[n].indexOf(term);
      if (index < 0) continue;
      const match = { path, line: n + 1, column: index + 1, excerpt: excerpt(lines[n], index, term.length) };
      available -= JSON.stringify(match).length + 1;
      if (available < 0 || matches.length >= limit) return more(i, n + 1);
      matches.push(match);
    }
  }
  return { untrusted: true, matches, skipped, truncated: false };
}
