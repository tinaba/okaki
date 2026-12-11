# Quality Gates

**Load when:** selecting tests, reviewing changes, benchmarking, validating delegated work, or deciding release/readiness status.

## 1. Define the gate before implementation

Translate the request into observable acceptance criteria. Identify applicable checks based on the changed behavior and risk, not merely on files touched.

A normal implementation should consider, as relevant:

- formatting and static analysis;
- focused unit/component tests;
- integration or contract tests;
- security and dependency checks;
- migration, compatibility, or rollback checks;
- documentation or generated-artifact consistency;
- performance or resource regression tests;
- manual review of user-visible behavior.

## 2. Test order

1. Run the narrowest useful check while iterating.
2. Run the repository's standard checks for the affected component.
3. Run broader integration, security, performance, or release checks when risk warrants.
4. Re-run invalidated checks after conflict resolution or material edits.

Do not disable, skip, delete, weaken, or rewrite a failing check solely to obtain a pass. A test change requires a valid requirement or behavior change and must remain reviewable.

## 3. Gate outcomes

| Outcome | Meaning |
|---|---|
| `PASS` | Required checks succeeded and evidence is available |
| `PASS_WITH_LIMITATIONS` | Objective is met, but explicitly accepted non-blocking limits remain |
| `BLOCKED` | A required check cannot run because a dependency or environment is unavailable |
| `FAIL` | A required check ran and did not meet its criterion |
| `NOT_APPLICABLE` | The check does not apply, with rationale recorded |

Never report `BLOCKED` as `PASS`. A partial or unverified result must be named as such.

## 4. Review requirements

Review the complete diff or equivalent change set for:

- scope and requirement alignment;
- unintended or unrelated changes;
- security, privacy, permission, and data-handling effects;
- concurrency, error-path, and rollback behavior;
- compatibility and migration impact;
- test adequacy and evidence quality;
- comments and documentation that remain accurate.

Delegated work requires parent-level integration review.

## 5. Evidence and completion

Report exact commands/checks and results. When a check was not run, state why and what would be required. Preserve logs or durable pointers for mandatory gates.

Release or production readiness also requires the approvals in [`approval.md`](approval.md) and any organization-specific protected-environment controls.
