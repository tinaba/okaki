#!/usr/bin/env bash
# Review gate for the build-heavy CI jobs (engine / engine-linux / clang-tidy).
#
# Usage (inside the review-gate job, or locally for a dry run):
#   EVENT_NAME=... PR_NUMBER=... REPO=owner/name HEAD_SHA=... \
#     GH_TOKEN=... scripts/ci_review_gate.sh
#
# Writes to $GITHUB_OUTPUT (stdout when unset):
#   heavy=true|false   whether the build-heavy jobs should run
#   reason=<code>      non-pr-event | no-ai-reviewer | reviewed-clean
#                      | awaiting-head-review | unresolved-ai-threads
#                      | gate-error-failopen
#   detail=<text>      optional human-readable context
# A verdict table is appended to $GITHUB_STEP_SUMMARY when set (i.e. in Actions).
#
# Semantics (mirrored in the ci.yml header and .github/skills/pr-workflow):
#   * Non-PR events (push to main, workflow_dispatch) => heavy=true. Reviews
#     never gate main; path-gating and merge state decide there.
#   * No AI reviewer on the PR => heavy=true (preserve today's behaviour).
#   * An AI reviewer is present => heavy=true only when BOTH hold:
#       (a) every AI reviewer has a review on the PR head SHA — i.e. their
#           comments are "done" for the current code; and
#       (b) there are zero UNRESOLVED review threads started by an AI reviewer
#           (human-started threads never block).
#   * Any script/API failure => heavy=true + ::warning (fail OPEN: a gate bug
#     must not silently hide real coverage; workflow_dispatch always runs all).
#
# AI reviewers = (requested reviewers U reviewers who submitted a review)
# intersected with the AI list. The AI list is CI_AI_REVIEWERS (comma-separated
# logins, default "devin-ai-integration,Copilot"); matching is case-insensitive
# and ignores a trailing "[bot]", and any login ending in "[bot]" is also treated
# as an AI reviewer. NOTE: the reviews API reports Devin as
# "devin-ai-integration[bot]" while review-thread comments report it as
# "devin-ai-integration"; the "[bot]"-stripping normalization bridges the two.
set -uo pipefail

out="${GITHUB_OUTPUT:-/dev/stdout}"
summary="${GITHUB_STEP_SUMMARY:-}"

EVENT_NAME="${EVENT_NAME:-}"
PR_NUMBER="${PR_NUMBER:-}"
REPO="${REPO:-}"
HEAD_SHA="${HEAD_SHA:-}"
AI_REVIEWERS_RAW="${CI_AI_REVIEWERS:-devin-ai-integration,Copilot}"

log() { printf '%s\n' "$*"; }

# Trim leading/trailing whitespace from $1 (assigns to REPLY).
trim() {
  local s="$1"
  s="${s#"${s%%[![:space:]]*}"}"
  s="${s%"${s##*[![:space:]]}"}"
  REPLY="$s"
}

# is_ai <login> — exit 0 when the login denotes an AI reviewer.
is_ai() {
  local login="$1" ai norm
  norm="${login,,}"                 # lowercase
  norm="${norm%\[bot\]}"            # drop a trailing [bot] for comparison
  local IFS=','
  for ai in $AI_REVIEWERS_RAW; do
    trim "$ai"; ai="$REPLY"
    [ -z "$ai" ] && continue
    ai="${ai,,}"; ai="${ai%\[bot\]}"
    if [ "$norm" = "$ai" ]; then return 0; fi
  done
  case "$login" in
    *"[bot]") return 0 ;;           # any GitHub App bot is an AI reviewer
  esac
  return 1
}

emit() { # heavy reason [detail]
  printf 'heavy=%s\n' "$1" >> "$out"
  printf 'reason=%s\n' "$2" >> "$out"
  if [ -n "${3:-}" ]; then printf 'detail=%s\n' "$3" >> "$out"; fi
}

summarize() { # heavy reason [detail]
  [ -n "$summary" ] || return 0
  {
    echo "### Review gate"
    echo
    echo "| Field | Value |"
    echo "| --- | --- |"
    echo "| Heavy CI | $1 |"
    echo "| Reason | \`$2\` |"
    [ -n "${3:-}" ] && echo "| Detail | $3 |"
    echo "| Event | ${EVENT_NAME:-<unset>} |"
    echo "| PR | ${PR_NUMBER:-<none>} |"
    echo "| Head | ${HEAD_SHA:0:7} |"
    echo "| AI reviewer list | \`${AI_REVIEWERS_RAW}\` |"
  } >> "$summary"
}

failopen() { # message
  local msg="$1"
  echo "::warning::review-gate: ${msg} — failing open (heavy CI will run)."
  log "REVIEW GATE: fail-open (${msg})"
  emit true gate-error-failopen "$msg"
  summarize true gate-error-failopen "$msg"
  exit 0
}

# --- event scope ------------------------------------------------------------
case "$EVENT_NAME" in
  pull_request|pull_request_review) : ;;
  *)
    log "REVIEW GATE: non-PR event '${EVENT_NAME:-<unset>}'; gate open."
    emit true non-pr-event ""
    summarize true non-pr-event ""
    exit 0
    ;;
esac

[ -n "$PR_NUMBER" ] && [ -n "$REPO" ] || failopen "missing PR_NUMBER/REPO env"
command -v gh >/dev/null 2>&1 || failopen "gh CLI not available"
gh auth status >/dev/null 2>&1 || failopen "gh not authenticated (set GH_TOKEN)"

# --- collect candidate reviewers --------------------------------------------
requested="$(gh api "repos/$REPO/pulls/$PR_NUMBER/requested_reviewers" --jq '.users[].login' 2>/dev/null)" \
  || failopen "failed to read requested reviewers"
reviews_tsv="$(gh api "repos/$REPO/pulls/$PR_NUMBER/reviews" --paginate --jq '.[] | [.user.login, .commit_id, .state] | @tsv' 2>/dev/null)" \
  || failopen "failed to read reviews"

candidates="$(printf '%s\n%s\n' "$requested" "$(printf '%s\n' "$reviews_tsv" | cut -f1)" | sed '/^$/d' | sort -u)"

ai_reviewers=""
while IFS= read -r login; do
  [ -z "$login" ] && continue
  if is_ai "$login"; then ai_reviewers="${ai_reviewers}${login}"$'\n'; fi
done <<< "$candidates"
ai_reviewers="$(printf '%s' "$ai_reviewers" | sed '/^$/d' | sort -u)"

if [ -z "$ai_reviewers" ]; then
  log "REVIEW GATE: no AI reviewer on PR #${PR_NUMBER}; gate open."
  emit true no-ai-reviewer ""
  summarize true no-ai-reviewer ""
  exit 0
fi
log "AI reviewers: $(printf '%s' "$ai_reviewers" | tr '\n' ' ')"

# --- (a) every AI reviewer has a review on the head SHA ---------------------
while IFS= read -r ai; do
  [ -z "$ai" ] && continue
  on_head="$(printf '%s\n' "$reviews_tsv" | awk -F'\t' -v u="$ai" -v h="$HEAD_SHA" '$1==u && $2==h {print "yes"; exit}')"
  if [ -z "$on_head" ]; then
    log "REVIEW GATE: AI reviewer '${ai}' has no review on head ${HEAD_SHA:0:7}; heavy CI deferred."
    emit false awaiting-head-review "ai=${ai}"
    summarize false awaiting-head-review "${ai} has not reviewed head ${HEAD_SHA:0:7}"
    exit 0
  fi
done <<< "$ai_reviewers"

# --- (b) zero unresolved AI-started review threads --------------------------
threads_tsv="$(gh api graphql \
  -f query='query($owner:String!,$name:String!,$number:Int!){repository(owner:$owner,name:$name){pullRequest(number:$number){reviewThreads(first:100){nodes{isResolved isOutdated comments(first:1){nodes{author{login}}}}}}}}' \
  -F owner="${REPO%%/*}" -F name="${REPO##*/}" -F number="$PR_NUMBER" \
  --jq '.data.repository.pullRequest.reviewThreads.nodes[] | [(.isResolved|tostring), (.isOutdated|tostring), (.comments.nodes[0].author.login // "")] | @tsv' 2>/dev/null)" \
  || failopen "failed to read review threads"

unresolved_ai=0
unresolved_human=0
while IFS=$'\t' read -r resolved outdated author; do
  [ -z "$resolved" ] && continue
  if [ "$resolved" = "false" ]; then
    if is_ai "$author"; then
      unresolved_ai=$((unresolved_ai + 1))
    else
      unresolved_human=$((unresolved_human + 1))
    fi
  fi
done <<< "$threads_tsv"

if [ "$unresolved_ai" -gt 0 ]; then
  log "REVIEW GATE: ${unresolved_ai} unresolved AI review thread(s) on PR #${PR_NUMBER}; heavy CI deferred."
  emit false unresolved-ai-threads "unresolved_ai=${unresolved_ai} unresolved_human=${unresolved_human}"
  summarize false unresolved-ai-threads "${unresolved_ai} unresolved AI thread(s)"
  exit 0
fi

log "REVIEW GATE: all AI reviewers reviewed head and no unresolved AI threads; heavy CI runs."
emit true reviewed-clean "unresolved_human=${unresolved_human}"
summarize true reviewed-clean "no unresolved AI threads (human unresolved: ${unresolved_human})"
exit 0