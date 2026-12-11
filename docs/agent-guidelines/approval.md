# Approval and Authority

**Load when:** risk is elevated, authority is uncertain, an exception is needed, or an action is destructive, externally visible, security-sensitive, or production-impacting.

## 1. Quick risk screen

Treat work as **elevated risk** if it can:

- modify production, shared infrastructure, permissions, credentials, secrets, billing, or external communications;
- delete or irreversibly transform data, history, branches, environments, or artifacts;
- change security/privacy controls, legal/compliance behavior, public interfaces, or user data handling;
- deploy, release, merge across protected boundaries, or trigger a financial/contractual commitment;
- bypass a mandatory check or use a model/routing exception;
- create a material blast radius that is difficult to test or roll back.

Routine, reversible edits confined to an approved workspace are normally lower risk, but local policy may override this default.

## 2. Approval rules

- Obtain approval **before** the consequential action, not after it.
- Approval must come from a human or external authority designated by the adopting organization.
- An agent may not approve its own action, exception, expanded scope, or risk downgrade.
- Approval is limited to its recorded task, action, scope, environment, validity, and conditions.
- A prior approval must not be reused for a materially different action or session.
- Platform and organizational policy cannot be overridden by project-level approval.

## 3. Minimum approval record

Record:

- task/session ID and requested action;
- reason and expected benefit;
- affected systems, data, users, and environments;
- risk, blast radius, rollback plan, and validation plan;
- requested exception, if any;
- approver identity/role, decision, timestamp, validity, and conditions;
- durable evidence pointer.

## 4. Missing or ambiguous authority

If required approval is unavailable or ambiguous, continue independent safe analysis where useful but do not perform the gated action. Preserve state and report the exact decision needed.

Emergency handling must be explicitly defined by local policy. “Urgent” alone does not authorize bypass.

## 5. Exceptions

An exception must be narrower than the rule it modifies and time-bounded where practical. After execution, verify that use stayed within scope and record any variance.

Repeated exceptions indicate a policy, tooling, or workflow defect and should trigger governance review rather than becoming an informal standing permission.
