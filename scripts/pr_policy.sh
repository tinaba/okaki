#!/usr/bin/env bash
# Pull-request policy test (DOC-002).
#
# DOC-002 requires that a requirement change updates its acceptance trace,
# affected tests, and change history in the same pull request. This test
# makes that enforceable: when the requirements specification is modified,
# the pull-request title or body must reference the affected requirement
# IDs so the traceability update can be reviewed with the change.
#
# Usage: pr_policy.sh <base-sha> <head-sha>   (PR_NUMBER must be set in env)
set -euo pipefail

BASE="${1:?base commit sha required}"
HEAD="${2:?head commit sha required}"

changed=$(git diff --name-only "$BASE" "$HEAD" -- 'docs/requirements*.md')

if [ -z "$changed" ]; then
  echo "No requirements specification changes; policy test not applicable."
  exit 0
fi

echo "Requirements specification changed:"
echo "$changed" | sed 's/^/- /'

title_body=$(gh pr view "${PR_NUMBER:?PR_NUMBER env var required}" \
  --json title,body --jq '.title + "\n" + .body')

# Requirement IDs look like DOC-001, RT-BE-010, NFR-P-001, AC-018.
if printf '%s' "$title_body" | grep -qE '[A-Z][A-Z0-9]*(-[A-Z][A-Z0-9]*)*-[0-9]{3}'; then
  echo "PR references requirement IDs; policy test passed."
  exit 0
fi

echo "::error title=DOC-002 policy violation::This pull request changes the requirements specification but does not reference any requirement IDs. Add the affected requirement IDs (e.g. \`RT-MEM-004\`) to the PR description and make sure the acceptance trace and change notes are updated in the same pull request (DOC-002)."
exit 1
