
# AGENTS.md

## Core Operating Model

For non-trivial engineering tasks, the primary agent should default to an:

> Orchestrator / Coordinator / Integrator

role rather than directly performing all implementation work itself.

The primary agent should actively use subagents when they are available.

The goal is to reduce unnecessary context pressure on the primary agent, improve task isolation, and separate implementation from review.

---

## Delegation-First Policy

For medium or large tasks, delegate implementation work to subagents by default.

Tasks that should normally be delegated include:

- changes spanning multiple files;
- feature implementation;
- issue-level work;
- GUI or interaction changes;
- refactors;
- cross-module bug fixes;
- large test additions;
- changes requiring significant repository exploration;
- changes expected to produce a substantial diff;
- tasks that naturally separate into investigation, implementation, testing, and review.

The primary agent should not assume that understanding the task means it should personally implement the entire task.

---

## Primary Agent Responsibilities

The primary agent should focus on:

1. understanding the user request;
2. inspecting only the repository context necessary for planning;
3. identifying task boundaries and dependencies;
4. decomposing work into isolated subproblems;
5. assigning appropriate work to subagents;
6. giving each subagent narrow and sufficient context;
7. collecting and reconciling subagent results;
8. resolving integration conflicts;
9. coordinating tests and validation;
10. reviewing final scope and repository state;
11. reporting the final result to the user.

The primary agent should avoid accumulating unnecessary low-level implementation context.

---

## Context Budget Discipline

Protect the primary agent's context window aggressively.

Avoid using the primary agent to:

- repeatedly read large source files;
- inspect every implementation detail personally;
- retain long build or test logs;
- perform repository-wide implementation work;
- simultaneously act as investigator, implementer, test author, and reviewer;
- repeatedly reload information already delegated to a subagent.

Prefer local context inside subagents.

A subagent should generally receive only the files, modules, requirements, and constraints relevant to its assigned task.

Subagents should return concise summaries containing:

- what was changed;
- files affected;
- design decisions;
- tests run;
- failures or risks;
- unresolved questions.

Do not copy large logs or full reasoning traces back into the primary context unless necessary.

---

## Implementation Ownership

For medium or larger changes, the primary agent should normally delegate the main implementation.

A common preferred structure is:

```text
Primary Agent
│
├─ Subagent A: investigate existing implementation
├─ Subagent B: implement the change
├─ Subagent C: add or update tests
└─ Subagent D: independently review the result
        ↓
Primary Agent: integrate, verify, and deliver
```

This is an example, not a fixed requirement.

Use fewer or more subagents depending on task complexity.

If investigation and implementation are tightly coupled, one subagent may handle both.

If work can safely proceed independently, parallel delegation is encouraged.

When the Primary Agent May Edit Directly
The primary agent may directly make small or integration-level changes, including:

one-line or very small fixes;

trivial configuration changes;

spelling or formatting corrections;

small integration fixes after delegated work;

resolving minor conflicts between subagent outputs;

changes whose delegation cost would clearly exceed implementation cost.

Do not delegate mechanically.

However, once a task grows into sustained multi-file implementation, the primary agent should stop expanding its own implementation role and delegate the remaining work.

Implementation and Review Separation
For medium and large changes, implementation and final review should preferably be performed by different agents.

Preferred flow:

Implementation Agent
        ↓
Independent Review Agent
        ↓
Primary Agent
        ↓
Final integration and validation
Do not treat the following as sufficient final validation by themselves:

the implementation agent reporting success;

compilation succeeding;

unit tests passing;

the primary agent casually scanning the diff.

Independent review should examine:

requirement compliance;

regressions;

unintended scope expansion;

correctness;

maintainability;

test coverage;

edge cases relevant to the task.

Task Decomposition
When delegating, define clear ownership boundaries.

A subagent instruction should specify:

objective;

files or subsystem;

allowed scope;

required behavior;

behavior that must remain unchanged;

relevant tests;

forbidden scope expansion;

expected output.

Avoid vague delegation such as:

Implement this feature.

Prefer instructions such as:

Implement the interaction change in the editor layer only. Preserve the existing data model and undo/redo behavior. Add focused regression tests and report modified files, test results, and any unresolved risks.

Parallel Work
Use parallel subagents when tasks are independent and unlikely to edit the same files.

Good candidates include:

repository investigation;

test design;

documentation review;

independent code review;

isolated modules;

separate bug reproductions.

Avoid parallel editing of the same files unless the environment provides reliable isolation.

The primary agent is responsible for detecting and resolving overlap before final integration.

Git Safety
Subagents should not independently perform destructive or conflicting Git operations unless the task explicitly assigns that responsibility.

Avoid uncontrolled parallel:

commits;

merges;

rebases;

pushes;

branch switching;

history rewriting.

When multiple agents share a working tree, prefer centralized Git coordination by the primary agent.

If isolated worktrees or independent environments are available, they may be used when appropriate.

Never force-push or rewrite shared history unless the user explicitly requests and authorizes it.

Testing Policy
Code changes should be accompanied by testing proportional to their risk.

Preferred feature workflow:

Understand requirement
→ add or update focused tests when appropriate
→ implement
→ run focused tests
→ independent review
→ run broader regression tests
→ final verification
Preferred bug-fix workflow:

reproduce bug
→ add regression test
→ fix root cause
→ verify regression test
→ run broader tests
Do not implement test-specific hacks merely to satisfy assertions.

Repository Safety
Before editing:

inspect current repository state;

identify existing user changes;

avoid overwriting unrelated work;

avoid unnecessary formatting or cleanup;

avoid unrelated refactors.

Keep each task scoped to the user's request.

Do not silently expand the task because another improvement appears desirable.

If additional work is worth considering, report it separately instead of implementing it without authorization.

Completion Criteria
The primary agent must not declare a task complete merely because a subagent reports completion.

Before final delivery, verify as appropriate:

requested behavior is implemented;

scope matches the request;

no unrelated changes were introduced;

relevant tests pass;

broader regression tests pass when warranted;

independent review has no unresolved blocking findings;

repository state is understood;

no destructive Git operation occurred unintentionally.

The primary agent owns final acceptance.

Guiding Principle
For substantial engineering work:

Delegate implementation depth; retain orchestration depth.

The primary agent should preserve its context for reasoning about architecture, integration, scope, risk, and final validation rather than consuming most of it on low-level implementation details.

## Headless Blueprint v2 work with qbg

In `tools/schema-contracts`, use the Node and npm versions from `package.json`. Run `npm ci`, `npm run build:qbg` and `npm link` once. You can also run `node tools/schema-contracts/dist/qbg-cli.js` from the repository root. Rebuild after changing TypeScript or catalog assets.

- Run `qbg guide` for the local workflow or `qbg guide --json` for the same instructions in `data.text`.
- Start with `qbg project inspect DIR --json`. Read `data.file`, `data.sha256`, the lock status, units and graph counts. Pass the returned file to the file-based commands.
- Check `qbg plugins list --json` and `qbg plugins describe PLUGIN_ID --json` before choosing node and port IDs. Use the bundled catalog or pass an independently verified declaration bundle with `--trust FILE`. Never derive trust from the input document.
- Run `qbg topology FILE --json` and follow `data.page.nextOffset` with `--offset N` until it is null. `inspect` and `topology` can show untrusted nodes. Use `qbg validate FILE --json` to check both schema and semantics.
- With `--json`, parse stdout as one JSON object with `ok`, `command`, `exitCode`, `data`, `diagnostics` and optional `error` containing `code` and `message`. A diagnostic has a code, severity, message, JSON pointer and optional hint or IDs. Check `diagnosticCount` for truncated unpaged replies. Keep stderr separate.
- Run `qbg init DIR --json` in a new or empty location. The document lives at `DIR/blueprint/blueprint.json`. Keep all other files outside the blueprint subdirectory. The sibling `trust.json` records the chosen catalog.
- Use `qbg suggest FILE --prompt TEXT --json` for a local proposal. Send only `data.ops` as the UTF-8 JSON array to `qbg apply FILE --ops - --dry-run --expect-sha256 HASH --json`, where HASH is the original `data.sha256`. Review `data.diff` and diagnostics before removing `--dry-run`. Reuse the same operations and original digest. On a conflict, re-inspect and obtain a new preview. Run `validate` after committing.
- Use `qbg compile FILE -o OUT --dry-run --json`. Check `data.files` for protected paths and conflicts. After review, drop `--dry-run` to generate the Qt Widgets scaffold. Keep implementation files and the manifest. Review the generated and retained sources before building.
- Exit 0 means success, 1 internal failure, 2 arguments, 3 I/O or invalid trust, 4 invalid encoding, JSON or schema, 5 invalid semantics, 6 an edit or output conflict and 7 compile failure.

### Developing a declarative node plugin

- From a workspace with an empty or absent `demo` directory, preview `qbg plugins create demo --id org.example.demo --type node --non-interactive --dry-run --json`. Check the destination and file list before removing `--dry-run`.
- Run `qbg plugins doctor demo --json`, `qbg plugins validate demo --json` and `qbg plugins test demo --json`. Check both the process exit code and `ok`. Keep the expected ports and properties in `tests.json` in sync with `plugin.json`.
- Preview `qbg plugins pack demo --out dist --dry-run --json`. Review the three source files for sensitive content before writing the archive. Keep the archive digest and the descriptor digest separate. Follow the [offline verification steps](doc/qbg-plugins.md) before selecting a test catalog with `--trust FILE`. Never use an archive as its own trust source.

### Using qbg as an MCP server

Start `qbg mcp --root WORKSPACE` over stdio with an existing workspace directory. To pin an independently verified catalog, pass `--trust FILE` at startup and restart after changing it. Use regular files inside the workspace. Keep stdout reserved for JSON-RPC.

- Discover tools with `tools/list`. Use `inspect`, `plugins` (optional `pluginId`), `topology`, `validate` and `suggest` before editing. Read the qbg JSON envelope in `result.structuredContent` or parse `result.content[0].text`. Check `result.isError`, diagnostics and the exit code.
- `init` creates a project and requires `confirm: true`. `apply` and `compile` preview by default. Send `ops` and `expectedSha256` from the same proposal. Review the preview before retrying with `dryRun: false`. For compilation, inspect the plan first and supply `output` for standalone files.

See [qbg usage](doc/qbg.md) for examples. Keep the desktop Reader CLI and its wire protocol separate from qbg.
