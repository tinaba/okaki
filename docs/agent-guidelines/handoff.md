# Handoff and Recovery

**Load when:** another agent or person will continue work, a session is paused for later, or recovery from interruption is required.

## 1. Handoff package

A handoff must let a competent successor continue without reconstructing hidden context. Include:

- objective, current status, and explicit definition of done;
- completed work and durable pointers to changes;
- repository, branch/worktree, environment, and baseline state;
- decisions, assumptions, and approvals with scope/validity;
- checks run, exact outcomes, and evidence locations;
- unresolved issues, known failures, risks, and rejected approaches;
- next recommended actions in dependency order;
- rollback/recovery instructions and owners.

Do not include secrets in the handoff. Point to the approved secret-management mechanism instead.

## 2. Status vocabulary

Use one of:

- `COMPLETE` — accepted outcome and required checks are complete;
- `READY_FOR_REVIEW` — implementation is complete, but human or protected review remains;
- `PAUSED` — state is safe and a named condition is required to resume;
- `BLOCKED` — progress depends on an unavailable external input;
- `FAILED` — the attempted approach did not meet acceptance criteria;
- `CANCELLED` — work was intentionally terminated.

## 3. Receiver validation

The receiver must verify the referenced state instead of trusting a prose summary. Confirm branch/workspace identity, inspect outstanding changes, validate approval scope, and re-run stale or critical checks before proceeding.

## 4. Recovery

After interruption:

1. locate the latest durable session/handoff record;
2. compare it with current repository/system state;
3. identify uncommitted, partial, or externally applied changes;
4. restore a safe checkpoint or isolate uncertain state;
5. revalidate requirements, approvals, and quality evidence;
6. continue only from a clearly documented state.

## 5. Archival

Archive records according to local retention policy. Delete temporary environments, branches, or artifacts only when ownership is clear, retention needs are met, and deletion is authorized. Record destructive cleanup separately from the implementation result.
