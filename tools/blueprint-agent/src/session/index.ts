import { randomUUID } from "node:crypto";
import { homedir } from "node:os";
import path from "node:path";
import { AgentError, type Turn } from "../contracts.ts";
import { projectState } from "../project/state.ts";
import { checkCancelled, type Workspace } from "../workspace/index.ts";
import { boundedHistory, decode, digest, encode, invalid, type SessionRecord, validateId } from "./record.ts";
import { assertCheckpoint, commit, conflict, load, locate, missing } from "./storage.ts";

export interface SessionBinding {
  workspace: Workspace;
  provider: string;
  model: string;
  endpoint: string;
}

export interface SessionSnapshot {
  readonly id: string;
  readonly revision: number;
  readonly history: Turn[];
  /** The persisted baseline, including when the workspace has changed on resume. */
  readonly projectState: string;
  readonly workspaceChanged: boolean;
}

export interface SessionSaveOptions {
  expectedProjectState?: string;
  signal?: AbortSignal;
}

interface Lease {
  workspace: Workspace;
  binding: string;
  id: string;
  revision: number;
  previous: string;
}

function bind({ workspace, provider, model, endpoint }: SessionBinding) {
  if (![provider, model, endpoint].every(value => typeof value === "string")) invalid();
  const binding = digest(JSON.stringify([workspace.root, workspace.identity, provider, model, endpoint]));
  return { workspace, binding };
}

async function guarded<T>(operation: () => Promise<T>): Promise<T> {
  try { return await operation(); }
  catch (error) {
    if (error instanceof AgentError) throw error;
    // Native file errors can carry a full path or input fragments.
    throw new AgentError("SESSION_IO", "Could not access local session storage.");
  }
}

/** Local, bounded conversation checkpoints. No credentials, approvals or tool state are restored. */
export class SessionStore {
  readonly #directory: string;
  readonly #leases = new WeakMap<SessionSnapshot, Lease>();

  constructor(directory = path.join(homedir(), ".blueprint-agent", "sessions")) {
    this.#directory = directory;
  }

  #attach(record: SessionRecord, workspace: Workspace, currentState = record.state): SessionSnapshot {
    const { id, revision, binding, history } = record;
    const snapshot = { id, revision, history, projectState: record.state, workspaceChanged: record.state !== currentState };
    this.#leases.set(snapshot, { workspace, binding, id, revision, previous: digest(encode(record)) });
    return snapshot;
  }

  create(input: SessionBinding): Promise<SessionSnapshot> {
    return guarded(async () => {
      const { workspace, binding } = bind(input);
      const id = randomUUID();
      const state = await projectState(workspace);
      const location = await locate(this.#directory, workspace.root, id, true);
      const record = { id, revision: 1, binding, state, history: [] };
      await commit(location, encode(record));
      return this.#attach(record, workspace);
    });
  }

  resume(id: string, input: SessionBinding): Promise<SessionSnapshot> {
    return guarded(async () => {
      validateId(id);
      const { workspace, binding } = bind(input);
      await workspace.assertRoot();
      const location = await locate(this.#directory, workspace.root, id, false);
      const record = decode(await load(location) ?? missing(), id);
      if (record.binding !== binding) {
        throw new AgentError("SESSION_MISMATCH", "The workspace or model configuration changed.");
      }
      const state = await projectState(workspace);
      return this.#attach(record, workspace, state);
    });
  }

  #lease(snapshot: SessionSnapshot): Lease {
    const lease = this.#leases.get(snapshot);
    if (!lease || snapshot.id !== lease.id || snapshot.revision !== lease.revision) conflict();
    return lease;
  }

  /** Recheck the on-disk checkpoint before requesting or using a remote approval. */
  assertCurrent(snapshot: SessionSnapshot, signal?: AbortSignal): Promise<void> {
    return guarded(async () => {
      checkCancelled(signal);
      const { workspace, id, previous } = this.#lease(snapshot);
      await workspace.assertRoot(signal);
      try {
        const location = await locate(this.#directory, workspace.root, id, false, signal);
        await assertCheckpoint(location, previous, signal);
      } catch (error) {
        if (error instanceof AgentError && ["SESSION_INVALID", "SESSION_NOT_FOUND"].includes(error.code)) conflict();
        throw error;
      }
    });
  }

  /** Pass the last returned snapshot and the complete updated user/assistant history. */
  save(snapshot: SessionSnapshot, turns: readonly Turn[], options: SessionSaveOptions = {}): Promise<SessionSnapshot> {
    return guarded(async () => {
      const { expectedProjectState, signal } = options;
      checkCancelled(signal);
      const lease = this.#lease(snapshot);
      const { workspace, id, binding, previous } = lease;
      const history = boundedHistory(turns);
      const checkedState = async () => {
        const state = await projectState(workspace, signal);
        if (expectedProjectState !== undefined && state !== expectedProjectState)
          throw new AgentError("STALE_PROJECT", "Workspace changed before saving the response.");
        return state;
      };
      const state = await checkedState();
      const location = await locate(this.#directory, workspace.root, id, false, signal);
      const record = { id, revision: lease.revision + 1, binding, state, history };
      await commit(location, encode(record), {
        previous, signal, beforePublish: expectedProjectState === undefined ? undefined : checkedState,
      });
      this.#leases.delete(snapshot);
      return this.#attach(record, workspace);
    });
  }
}
