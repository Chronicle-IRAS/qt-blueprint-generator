import { createHash, randomUUID } from "node:crypto";
import { AgentError, type Arguments, type Tool } from "../contracts.ts";
import {
  assertEditablePath, checkCancelled, checkText, type Workspace, type WorkspaceFile,
} from "../workspace/index.ts";
import { unifiedDiff } from "./diff.ts";

const MAX_PENDING = 16;
const MAX_FRAGMENT = 8192;
const SHA256 = /^[0-9a-f]{64}$/;

export interface ProposalView {
  readonly proposalId: string;
  readonly kind: "patch" | "blueprint";
  readonly path: string;
  readonly baseSha256: string;
  readonly targetSha256: string;
  readonly diff: string;
}

interface ProposalInput {
  kind: ProposalView["kind"];
  path: string;
  baseSha256: string;
  before: string;
  after: string;
}

interface Pending {
  view: ProposalView;
  file: WorkspaceFile;
  after: string;
}

interface Approval {
  approved: true;
  baseSha256: string;
  targetSha256: string;
  proposalId?: string;
}

function invalid(): never {
  throw new AgentError("INVALID_ARGUMENTS", "Invalid patch or preview parameters.");
}

function writeKind(kind: ProposalView["kind"]): "source" | "blueprint" {
  if (kind === "patch") return "source";
  if (kind === "blueprint") return "blueprint";
  return invalid();
}

/** One store per session. Keep the original file snapshot and target text private. */
export class ProposalStore {
  readonly #workspace: Workspace;
  readonly #pending = new Map<string, Pending>();
  readonly #lifetime = new AbortController();

  constructor(workspace: Workspace) {
    this.#workspace = workspace;
  }

  dispose(): void {
    this.#lifetime.abort();
    this.#pending.clear();
  }

  #signal(signal?: AbortSignal): AbortSignal {
    const lifetime = this.#lifetime.signal;
    checkCancelled(lifetime);
    checkCancelled(signal);
    return signal ? AbortSignal.any([lifetime, signal]) : lifetime;
  }

  #get(id: string): Pending {
    const entry = this.#pending.get(id);
    if (!entry) throw new AgentError("PROPOSAL_NOT_FOUND", "Proposal expired or unavailable.");
    return entry;
  }

  async #base(path: string, baseSha256: string, kind: ProposalView["kind"], signal: AbortSignal) {
    if (typeof path !== "string" || typeof baseSha256 !== "string" || !SHA256.test(baseSha256)) invalid();
    const target = writeKind(kind);
    assertEditablePath(path, target);
    const file = await this.#workspace.read(path, signal);
    if (file.sha256 !== baseSha256)
      throw new AgentError("STALE_FILE", "Read the current file before proposing changes.");
    await this.#workspace.assertEditable(file, signal, target);
    return file;
  }

  #save(kind: ProposalView["kind"], file: WorkspaceFile, after: string, signal: AbortSignal): ProposalView {
    checkCancelled(signal);
    checkText(after);
    if (file.text === after) throw new AgentError("NO_CHANGES", "The proposal makes no changes.");
    const view: ProposalView = Object.freeze({
      proposalId: randomUUID(),
      kind,
      path: file.path,
      baseSha256: file.sha256,
      targetSha256: createHash("sha256").update(after).digest("hex"),
      diff: unifiedDiff(file.path, file.text, after),
    });
    // JSON escaping may double the diff. Keep every ID visible to the host
    // within the kernel's tool result limit, before evicting another preview.
    if (Buffer.byteLength(JSON.stringify(view)) > 128 * 1024)
      throw new AgentError("PROPOSAL_LIMIT", "The serialized proposal exceeds 128 KiB.");
    if (this.#pending.size >= MAX_PENDING) this.#pending.delete(this.#pending.keys().next().value!);
    this.#pending.set(view.proposalId, { file, after, view });
    return view;
  }

  /** For trusted adapters, e.g. after validating a qbg batch in memory. */
  async register(input: ProposalInput, signal?: AbortSignal): Promise<ProposalView> {
    const active = this.#signal(signal);
    const { kind, path, baseSha256, before, after } = input;
    const file = await this.#base(path, baseSha256, kind, active);
    if (file.text !== before)
      throw new AgentError("STALE_FILE", "The proposal no longer matches the file.");
    return this.#save(kind, file, after, active);
  }

  async proposePatch(args: Arguments, signal?: AbortSignal): Promise<ProposalView> {
    const active = this.#signal(signal);
    if (!args || typeof args !== "object" || Array.isArray(args)) invalid();
    const { path, baseSha256, oldText, newText } = args;
    if (Object.keys(args).length !== 4 || typeof path !== "string" || typeof baseSha256 !== "string" ||
        typeof oldText !== "string" || !oldText || typeof newText !== "string" ||
        oldText.length > MAX_FRAGMENT || newText.length > MAX_FRAGMENT ||
        /[\ud800-\udfff]/u.test(oldText) || /[\ud800-\udfff]/u.test(newText)) invalid();
    const file = await this.#base(path, baseSha256, "patch", active);
    const at = file.text.indexOf(oldText);
    if (at < 0 || file.text.indexOf(oldText, at + 1) !== -1)
      throw new AgentError("PATCH_MISMATCH", "The original text must match exactly once.");
    const after = file.text.slice(0, at) + newText + file.text.slice(at + oldText.length);
    return this.#save("patch", file, after, active);
  }

  async preview(proposalId: string, signal?: AbortSignal): Promise<ProposalView> {
    const active = this.#signal(signal);
    const { file, view } = this.#get(proposalId);
    await this.#workspace.assertEditable(file, active, writeKind(view.kind));
    checkCancelled(active);
    return this.#get(proposalId).view;
  }

  /** Host only. Consume the ID once, including on a stale or failed write. */
  async apply(proposalId: string, approval: Approval, signal?: AbortSignal) {
    const active = this.#signal(signal);
    const { file, after, view } = this.#get(proposalId);
    if (approval?.approved !== true || approval.baseSha256 !== view.baseSha256 ||
        approval.targetSha256 !== view.targetSha256 ||
        (approval.proposalId !== undefined && approval.proposalId !== proposalId))
      throw new AgentError("APPROVAL_REQUIRED", "Approve this exact preview before applying it.");
    this.#pending.delete(proposalId);
    const written = await this.#workspace.applyApproved(file, after, true, active, writeKind(view.kind));
    return { path: written.path, sha256: written.sha256 };
  }
}

export function createPatchTools(store: ProposalStore): Tool[] {
  return [
    {
      name: "propose_patch",
      access: "propose",
      description: "Preview one exact replacement in an existing source file. Use its current SHA-256 and a unique original fragment. Preserve manual edits and line endings. No disk write.",
      parameters: {
        type: "object", additionalProperties: false,
        required: ["path", "baseSha256", "oldText", "newText"],
        properties: {
          path: { type: "string", minLength: 1, maxLength: 2048 },
          baseSha256: { type: "string", pattern: SHA256.source },
          oldText: { type: "string", minLength: 1, maxLength: MAX_FRAGMENT },
          newText: { type: "string", maxLength: MAX_FRAGMENT },
        },
      },
      execute: (args, ctx) => store.proposePatch(args, ctx.signal),
    },
    {
      name: "preview_diff",
      access: "read",
      description: "Read a pending source or blueprint diff after checking its baseline. No disk write.",
      parameters: {
        type: "object", additionalProperties: false, required: ["proposalId"],
        properties: { proposalId: { type: "string", minLength: 36, maxLength: 36 } },
      },
      async execute(args, ctx) {
        if (!args || Object.keys(args).length !== 1 ||
            typeof args.proposalId !== "string" || args.proposalId.length !== 36)
          invalid();
        return store.preview(args.proposalId, ctx.signal);
      },
    },
  ];
}
