# Session Management

**Load when:** starting, pausing, resuming, recovering, or closing agent work.

## 1. Start

Create or identify a session record when work is more than a trivial single edit. Capture:

- objective and in-scope repositories, paths, systems, and environments;
- acceptance criteria and known constraints;
- risk level and required approvals;
- current branch/workspace and relevant baseline state;
- expected checks and durable evidence location.

Inspect existing changes before editing. If user work, another agent's work, or an active incident may overlap, preserve it and isolate the new work.

## 2. Plan and execute

Use a concise plan for multi-step work. Keep exactly one current work item where practical. Update the plan when evidence changes scope, not merely to narrate routine actions.

During execution:

- prefer reversible steps and small checkpoints;
- keep the working tree or equivalent state recoverable;
- do not broaden permissions or objectives for convenience;
- record significant decisions, approval references, and failed approaches;
- stop when repeated attempts are not producing new evidence.

## 3. Pause or stop

Pause before an action when required approval is missing, the scope becomes materially ambiguous, a safety boundary is reached, or a required dependency is unavailable.

Stop immediately when any of the following occurs:

- an unapproved destructive or externally visible action is about to occur;
- credentials, sensitive data, or permissions may be exposed or misused;
- execution departs from the approved model/routing policy;
- continuing would overwrite unrelated work;
- a mandatory quality gate has failed and policy forbids bypass.

A stop record must state the last safe state, reason, evidence, incomplete steps, and exact resume condition.

## 4. Resume

Resume only after confirming:

1. the original objective remains valid;
2. repository/system state has not invalidated the prior plan;
3. the blocker is resolved or an explicit exception is approved;
4. required approvals are still valid and in scope;
5. the next action is clear and reversible where possible.

Re-run checks whose evidence may have become stale.

## 5. Close

A session is complete only when the requested result exists and the applicable quality gates pass, or when the outcome is explicitly reported as partial/blocked.

Record:

- outcome and files/systems changed;
- checks run and exact results;
- approvals or exceptions used;
- unresolved risks, failures, and assumptions;
- rollback or recovery information when applicable;
- next owner and next action if work remains.

Use [`handoff.md`](handoff.md) when another actor will continue the work.
