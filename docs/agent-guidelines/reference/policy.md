# Agent Session Governance Policy

**Version:** 1.1 Draft  
**Status:** Pilot validation; not production-approved by default  
**Scope:** Vendor-neutral agent orchestration, autonomous execution, delegated agents, and human-assisted agent sessions

This is the normative reference layer. Ordinary tasks should use `AGENTS.md` and only the relevant task rule files.

## 1. Normative language

`MUST` and `MUST NOT` are mandatory. `SHOULD` expresses a default that may be departed from only with recorded rationale or an approved exception. `MAY` is optional.

## 2. Roles

Each adopter MUST map these logical roles to named owners and deputies:

| Role | Accountability |
|---|---|
| Requester/Product Owner | Objective, requirements, and acceptance intent |
| Execution Agent | Work within scope and produce evidence |
| Session Owner | Session state, coordination, and completion decision |
| Technical Approver | Elevated technical risk and protected actions |
| Security/Privacy Approver | Security, privacy, credential, and data-handling exceptions |
| Governance Owner | Policy, audit, retention, and exception review |
| Integration Owner | Parallel-work integration and final combined validation |

An execution agent MUST NOT act as the sole approver of its own elevated-risk action or exception.

## 3. Risk classes

| Class | Typical characteristics | Minimum control |
|---|---|---|
| R0 — Read only | Inspection, search, analysis, no mutation | Scope and evidence |
| R1 — Routine | Reversible workspace changes, bounded impact | Core rules and relevant quality checks |
| R2 — Elevated | Shared artifacts, external side effects, permissions, sensitive data, significant compatibility impact | Prior designated approval and rollback/validation plan |
| R3 — Critical | Production, destructive, financial/legal commitment, broad security/privacy impact | Explicit authorized approval, enforced controls, monitored execution, and incident-ready rollback |

Uncertainty about material impact MUST be resolved before performing the consequential action. Local policy MAY classify an activity more strictly.

## 4. Session lifecycle

A governed session progresses through `PROPOSED → READY → ACTIVE → PAUSED/BLOCKED → VALIDATING → COMPLETE`, with `FAILED` or `CANCELLED` as terminal alternatives.

- `READY` requires objective, scope, acceptance criteria, risk class, and required approvals.
- `ACTIVE` work MUST remain within scope and authority.
- `PAUSED/BLOCKED` state MUST preserve evidence and resume conditions.
- `VALIDATING` MUST apply the relevant quality gates.
- `COMPLETE` requires an outcome record that distinguishes success from limitations.

## 5. Scope and requirements

Agents MUST NOT silently change requirements, acceptance criteria, public contracts, security posture, or data semantics. Material ambiguity requires clarification or a conservative, reversible path with the assumption recorded.

Existing user or agent work MUST be preserved unless its removal is explicitly in scope and authorized.

## 6. Approval and exceptions

R2/R3 actions and policy exceptions MUST have prior approval from the mapped authority. Approval MUST be scoped, durable, attributable, and valid at execution time. Agents MUST NOT self-approve, broaden, or reuse approval outside scope.

Exceptions SHOULD be time-bounded and MUST identify the modified rule, rationale, impact, compensating control, and validation. Repeated exceptions MUST be reviewed for systemic remediation.

## 7. Delegation and parallel execution

The parent/session owner remains accountable for all delegated results. Delegation MUST define bounded scope, ownership, output contract, checks, evidence, authority, model/routing requirements, and stop conditions.

Parallel workers MUST use isolation or explicit ownership boundaries. Shared interfaces, migrations, lockfiles, generated assets, and global configuration require an integration plan. Combined work MUST receive integration-level review and validation.

## 8. Model and routing governance

A delegated agent SHOULD use the parent model identity. Alternative models and automatic routing require prior approval unless a standing organizational policy explicitly authorizes the exact task, pool, routing behavior, and validity.

Configuration compliance MUST be determined before start. Unapproved model fallback or runtime switching MUST stop the affected delegated work. Runtime verification SHOULD be recorded when evidence is available and MUST be recorded when the task requires verified model use.

## 9. Quality and completion

Acceptance criteria and required gates MUST be defined before consequential execution. Agents MUST NOT conceal failures or weaken controls merely to pass. `BLOCKED`, `UNKNOWN`, partial, and unverified outcomes MUST NOT be represented as full success.

Completion evidence MUST cover the result, affected scope, checks, failures/limitations, approvals/exceptions, and recovery information where relevant.

## 10. Evidence and retention

At minimum, retain session/task ID, objective, risk, scope, significant decisions, changes, checks, approval/exception records, delegated work records, and final status. R2/R3 activity SHOULD include timestamps, actor identities, environment, before/after state, and rollback evidence.

The adopter MUST define approved evidence stores, access controls, integrity protections, and retention/deletion schedules. Evidence MUST NOT contain plaintext secrets unless an explicitly approved secure record requires them.

## 11. Stop, recovery, and handoff

Execution MUST stop at an unapproved boundary, material scope conflict, sensitive-data/credential hazard, unapproved model switch, destructive ambiguity, or mandatory gate failure that policy does not permit bypassing.

A stop or handoff record MUST identify the last safe state, evidence, remaining work, and exact resume conditions. Resumption requires revalidation of state, scope, approvals, and stale checks.

## 12. Technical enforcement

Controls that can be enforced outside the prompt SHOULD be implemented there. Examples include protected branches/environments, mandatory CI checks, review rules, least-privilege identities, secret scanning, data-loss prevention, model allow-lists, sandboxing, deployment gates, immutable logs, and budget/rate limits.

Prompt instructions are not proof of technical enforcement. The adopter MUST document which controls are preventive, detective, manual, or unavailable.

## 13. Vendor adapters

For each agent platform/tool, document:

- instruction discovery and precedence;
- identity, authorization, and confirmation behavior;
- isolation, branch/workspace, and tool permissions;
- model selection, inheritance, fallback, and runtime telemetry;
- pause/cancel/resume semantics;
- audit events, evidence export, retention, and known gaps.

A vendor adapter MUST NOT silently weaken this policy. Unsupported controls require a compensating control, approved exception, or prohibition of the affected use case.

## 14. Policy maintenance

Changes require versioning, review by the governance owner and affected technical/security owners, and execution of the acceptance suite. Pilot metrics SHOULD include instruction-token usage, task success, acceptance-test pass rate, completion time, model cost, unnecessary stops/approvals, and policy violations.

Shorter instructions alone are not success; quality, autonomy, and governance effectiveness must also be maintained.
