# Delegation and Parallel Work

**Load when:** using subagents, parallel workers, isolated workspaces, or delegated research/implementation.

## 1. Decide whether to delegate

Delegate only when parallelism, specialization, or isolation provides a clear benefit. Do not delegate a task whose scope or acceptance criteria are still unclear.

The parent agent remains accountable for decomposition, instructions, integration, and final verification.

## 2. Delegation contract

Every delegated unit must define:

- objective and explicit non-goals;
- permitted repositories, paths, tools, and environments;
- inputs and authoritative sources;
- expected output format and acceptance criteria;
- ownership boundaries and files the worker may modify;
- required checks and evidence;
- risk level, approval limits, and stop conditions;
- model/routing requirement from [`model-selection.md`](model-selection.md).

A subagent must not expand its own scope, approve its own exception, or delegate further unless that authority was explicitly included.

## 3. Parallel execution

For concurrent implementation:

- assign non-overlapping file or component ownership where possible;
- use separate branches, worktrees, sandboxes, or equivalent isolation;
- establish dependency order and integration owner;
- prohibit force-push, destructive reset, shared-state mutation, or environment changes without authorization;
- coordinate shared schemas, interfaces, lockfiles, migrations, and generated artifacts before editing them in parallel.

If work overlaps unexpectedly, pause the conflicting unit and reconcile ownership before continuing.

## 4. Results and integration

Each worker returns:

- concise outcome;
- changes made or evidence found;
- checks run and results;
- assumptions, failures, and unresolved risks;
- commit, patch, file, or other durable pointer where applicable.

The parent must inspect the result, resolve conflicts, run integration-level checks, and verify that the combined outcome still satisfies the original objective. A worker's “done” status is not acceptance.

## 5. Failure and cancellation

Cancel or re-scope a delegated unit when it repeatedly produces no new evidence, violates ownership boundaries, requires an unapproved action, or is superseded by another result.

Preserve useful partial work and record why it was not integrated. Never hide a failed subtask by omitting it from the final status.
