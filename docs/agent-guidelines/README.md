# Agent Session Guidelines

**Version:** 1.1 Draft for pilot validation  
**Language:** English  
**Scope:** Vendor-neutral autonomous and assisted software agents

> Keep agent instructions minimal. Keep governance comprehensive.

This directory separates always-on execution instructions from task-specific guidance and governance reference material. “Autopilot” means an autonomous orchestration capability; it does not refer to a particular vendor or product.

## Three-layer structure

| Layer | Purpose | Loading rule |
|---|---|---|
| L1 — Core | Minimal instructions for ordinary work | Load `AGENTS.md` at session start |
| L2 — Task rules | Instructions for a relevant activity | Load only the matching file |
| L3 — Reference | Policy, evidence specification, tests, and templates | Load only for audit, exception, interpretation, or policy maintenance |

## Task-rule index

| File | Load when the task involves |
|---|---|
| [`session.md`](session.md) | Session start, planning, pause, resume, recovery, or termination |
| [`delegation.md`](delegation.md) | Subagents, parallel execution, isolated workspaces, or integration |
| [`model-selection.md`](model-selection.md) | Model identity, inheritance, fallback, automatic routing, or runtime verification |
| [`quality.md`](quality.md) | Test selection, review, quality gates, benchmarks, or release readiness |
| [`approval.md`](approval.md) | Elevated risk, exceptions, external effects, destructive work, or authority |
| [`handoff.md`](handoff.md) | Transfer to another agent/person, archival, or later continuation |

## Governance reference

| File | Purpose |
|---|---|
| [`reference/policy.md`](reference/policy.md) | Normative operational policy, roles, risk model, evidence, enforcement, and vendor adapters |
| [`reference/acceptance-tests.md`](reference/acceptance-tests.md) | Eighteen minimum policy acceptance scenarios |
| [`reference/templates.md`](reference/templates.md) | Reusable YAML records for sessions, approvals, delegations, and handoffs |
| [`reference/change-log.md`](reference/change-log.md) | Version history and pilot status |

## Selection workflow

1. Start with `AGENTS.md`.
2. Classify the work using the quick screen in `approval.md` only if risk is unclear or elevated.
3. Load the smallest set of L2 files needed for the planned actions.
4. Open L3 only when an exception, audit, policy interpretation, or acceptance-test decision requires it.
5. Record which rules materially affected the result; do not copy the full guideline into task logs.

## Local adoption checklist

Before production use, the adopting organization must define:

- named role owners and deputies;
- risk and approval thresholds;
- evidence locations and retention periods;
- permitted models and routing policies;
- tool/vendor adapters and technical controls;
- required CI checks and protected environments;
- incident, privacy, and security escalation routes.

Project-specific instructions should live in a separate file and may strengthen, but must not silently weaken, these controls.
