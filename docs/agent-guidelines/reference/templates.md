# Governance Record Templates

Copy only the template needed for the current record. Store completed records in the organization's approved system, not in this reference file.

## Session

```yaml
session_id: ""
objective: ""
scope:
  repositories: []
  paths: []
  systems: []
non_goals: []
acceptance_criteria: []
risk_class: R0 | R1 | R2 | R3
required_approvals: []
workspace: ""
quality_gates: []
evidence_location: ""
status: PROPOSED | READY | ACTIVE | PAUSED | BLOCKED | VALIDATING | COMPLETE | FAILED | CANCELLED
```

## Approval or exception

```yaml
record_id: ""
session_id: ""
type: ACTION_APPROVAL | POLICY_EXCEPTION | MODEL_EXCEPTION | ROUTING_EXCEPTION
action_or_rule: ""
reason: ""
scope: ""
impact: ""
compensating_controls: []
rollback_plan: ""
validation_plan: ""
requested_by: ""
approver: ""
decision: APPROVED | REJECTED | NEEDS_CHANGES
conditions: []
valid_from: "<ISO-8601>"
valid_until: "<ISO-8601 or null>"
evidence: []
```

## Delegation

```yaml
delegation_id: ""
parent_session_id: ""
objective: ""
non_goals: []
ownership:
  repositories: []
  paths: []
inputs: []
output_contract: ""
acceptance_criteria: []
required_checks: []
authority_limits: []
stop_conditions: []
model_policy:
  parent_model: ""
  child_selection: ""
  configuration_state: PASS | APPROVED | PENDING | FAIL | N/A
  approval_record: null
result_evidence: []
```

## Handoff

```yaml
handoff_id: ""
session_id: ""
status: COMPLETE | READY_FOR_REVIEW | PAUSED | BLOCKED | FAILED | CANCELLED
objective: ""
completed_work: []
state:
  repository: ""
  branch_or_workspace: ""
  revision: ""
decisions: []
approvals: []
checks: []
known_failures: []
risks: []
next_actions: []
recovery_or_rollback: []
evidence: []
next_owner: ""
```
