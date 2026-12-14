#!/usr/bin/env bash
# Area-label resolver for issue-form intake (issue #111, development-plan §11.2).
#
# Issue forms cannot apply the `Area` dropdown answer as a label; only the
# form's static top-level `type:*` label is applied at submission. This script
# extracts the Area answer from an issue body and resolves it against the
# allowlist of the eleven documented `area:*` labels. The caller
# (.github/workflows/area-label.yml) decides what to do with the verdict.
#
# Usage:
#   scripts/area_label.sh < issue-body.txt
#
# Writes verdict lines to $GITHUB_OUTPUT (stdout when unset), in the style of
# scripts/ci_paths.sh:
#   verdict=valid         the body carries an allowlisted `area:*` answer
#   verdict=invalid       an Area/Primary-area section exists but its answer
#                         is missing or not allowlisted (caller asks for
#                         triage; never guess a label)
#   verdict=no-section    the body has no Area/Primary-area section (e.g. a
#                         non-form issue; caller stays silent)
#   label=<area:*>        set only when verdict=valid
#   detail=<text>         optional human-readable context
#
# The script always exits 0: resolution must never hard-fail the caller
# (fail-open — a labelling bug must not surface as a red check or block an
# issue). Section matching accepts the rendered form headings `### Area` and
# `### Primary area` (the epic form's label), case-insensitively; the answer
# is a standalone line inside that section.
set -uo pipefail

out="${GITHUB_OUTPUT:-/dev/stdout}"

emit() { # verdict [label] [detail]
  printf 'verdict=%s\n' "$1" >> "$out"
  if [ -n "${2:-}" ]; then printf 'label=%s\n' "$2" >> "$out"; fi
  if [ -n "${3:-}" ]; then printf 'detail=%s\n' "$3" >> "$out"; fi
}

# The eleven documented area labels (docs/development-plan.md §11.2; identical
# to the Area dropdown options in .github/ISSUE_TEMPLATE/*.yml and to the
# repository labels).
ALLOWLIST="area:control-plane area:engine area:api area:model area:admin \
area:console area:observability area:performance area:release \
area:governance area:security"

body_file="$(mktemp)"; trap 'rm -f "$body_file"' EXIT
cat > "$body_file"

# Pull the first standalone `area:*`-looking line out of the Area section:
# a level 2/3 heading whose text is "Area" or "Primary area" opens the
# section; any following heading closes it. Fenced code blocks (``` / ~~~)
# are skipped entirely, so a quoted Markdown example inside e.g. the
# "Observed behavior" field can never supply the answer. The same
# fence-aware scan distinguishes "section present but no usable answer"
# (HEADING) from "no section at all" (empty result).
# IGNORECASE is set in BEGIN rather than with a /re/i flag: some awk builds
# (e.g. the cygwin gawk used in local Git-Bash testing) mis-evaluate /i on
# this pattern and match every line.
result="$(awk '
  BEGIN { IGNORECASE = 1; infence = 0; inset = 0; heading = 0; found = 0; fchar = "" }
  {
    # Fenced-code recognition follows CommonMark closely enough for body
    # scanning: a backtick fence opens only when its line holds no further
    # backticks (an info string containing backticks is not a valid fence),
    # and a fence closes only on a line of at least as many of the same
    # delimiter characters. A stray inline-code line at the start of a line
    # (e.g. "```x```y") therefore cannot toggle the scanner into a fence.
    line = $0
    sub(/^[[:space:]]+/, "", line)
    if (!infence) {
      if (line ~ /^`{3,}[^`]*$/)       { infence = 1; fchar = "`"; next }
      if (line ~ /^~{3,}/)             { infence = 1; fchar = "~"; next }
    } else if ((fchar == "`" && line ~ /^`{3,}[[:space:]]*$/) ||
               (fchar == "~" && line ~ /^~{3,}[[:space:]]*$/)) {
      infence = 0; next
    }
  }
  infence { next }
  /^[[:space:]]*#{2,3}[[:space:]]+(Primary[[:space:]]+area|area)[[:space:]]*$/ {
    heading = 1; inset = 1; next
  }
  /^[[:space:]]*#/ { inset = 0 }
  # The answer is a standalone label name; surrounding backticks are
  # tolerated (API-filed issues often wrap it in inline code), then stripped.
  inset && $0 ~ /^[[:space:]]*`?area:[a-z-]+`?[[:space:]]*$/ {
    gsub(/^[[:space:]]+|[[:space:]]+$|`/, "")
    print "ANSWER"
    print
    found = 1
    exit
  }
  END { if (!found && heading) print "HEADING" }
' "$body_file")"

status="$(printf '%s\n' "$result" | sed -n '1p')"
case "$status" in
  ANSWER)
    answer="$(printf '%s\n' "$result" | sed -n '2p')"
    ;;
  HEADING)
    # Section present but no clean allowlist candidate inside (triage request).
    emit invalid "" "Area section found but contains no standalone 'area:*' answer line"
    exit 0
    ;;
  *)
    emit no-section ""
    exit 0
    ;;
esac

for allowed in $ALLOWLIST; do
  if [ "$answer" = "$allowed" ]; then
    emit valid "$answer"
    exit 0
  fi
done

emit invalid "" "answer '${answer}' is not an allowlisted area label"
exit 0