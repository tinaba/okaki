#!/usr/bin/env bash
# Changed-area detection for path-gated CI (ci.yml, docs.yml).
#
# Usage: scripts/ci_paths.sh <workflow> < changed-paths.txt
#   <workflow>  "ci" or "docs" - only the calling workflow's own changes
#               force all areas on (self-modification guard).
#
# Reads a newline-separated list of repository-relative changed paths on
# stdin and writes "<area>=true|false" lines to $GITHUB_OUTPUT (stdout if
# unset), for the areas: rust deny engine codegen conformance numerical docs.
#
# Rationale: the build-heavy gates (Windows/Linux engine builds with vcpkg
# gRPC, clang-tidy, Rust workspace tests) dominate Actions minutes, so the
# jobs consume these outputs as `if:` conditions and skip when their area
# is untouched by the push/PR. Skipped jobs still satisfy required checks.
# Any change to the calling workflow or to this script flips every area to
# true, so CI can never loosen its own gates while bypassing them.
#
# Visibility: the changed paths, top-level directories, and the per-area
# verdicts are echoed to the step log, and a verdict table is appended to
# $GITHUB_STEP_SUMMARY when set (i.e. inside Actions), so reviewers can
# confirm from the "Changed-area filter" job which directories were checked
# and why each gate ran or was skipped.
set -euo pipefail

workflow="${1:-ci}"
out="${GITHUB_OUTPUT:-/dev/stdout}"
summary="${GITHUB_STEP_SUMMARY:-}"

changed="$(mktemp)"; trap 'rm -f "$changed"' EXIT
cat > "$changed"

# Root-anchored grep -E patterns per area. Areas overlap where a build
# genuinely consumes the input (e.g. proto/ feeds both toolchains).
pattern_for() {
  case "$1" in
    rust)    printf '%s\n' '^Cargo\.(toml|lock)$|^apps/|^crates/|^rust-(toolchain|fmt)\.toml$|^clippy\.toml$|^proto/' ;;
    deny)    printf '%s\n' '^Cargo\.(toml|lock)$|^deny\.toml$' ;;
    # Triplet files and the sccache installer are build inputs the engine
    # jobs consume, so a change confined to either must run them rather than
    # skip untested. Only those two exact paths are anchored; the directory
    # alternatives stay prefix matches so every file under them is covered.
    engine)  printf '%s\n' '^engine/|^proto/|^\.github/vcpkg-triplets/|^\.github/scripts/install-sccache\.sh$' ;;
    codegen) printf '%s\n' '^proto/|^schema/|^docs/errors\.md$|^docs/runbooks/|^crates/errors/src/codes\.rs$|^engine/core/include/okaki/error_codes\.h$|^scripts/(gen_errors\.py|proto_inventory\.sh|check_runbooks\.py|validate_matrix\.py)$' ;;
    # engine/core/ joins the pattern because the conformance runner
    # (engine/core/tests/conformance_runner.cpp) compiles against the whole
    # core library: a core change can change the verdict the vectors assert,
    # so the corpus must re-run rather than stay green against a stale runner.
    conformance) printf '%s\n' '^tests/conformance/|^schema/|^docs/references/|^engine/core/' ;;
    # tests/numerical/ is the driver + vectors; engine/kernels/ holds the
    # runner and the kernels it proves, so either side must re-run the suite.
    # The top-level engine CMakeLists registers the kernels subdirectory: if
    # a build refactor drops that registration, ctest would silently run
    # without the numerical runner, so changes there re-run the suite too.
    numerical) printf '%s\n' '^tests/numerical/|^engine/kernels/|^engine/CMakeLists\.txt$|^schema/capability/' ;;
    docs)    printf '%s\n' '^docs/requirements\.md$|^scripts/(validate_requirements\.py|pr_policy\.sh)$' ;;
    ci)      printf '%s\n' "^\.github/workflows/${workflow}\.yml$|^scripts/ci_paths\.sh$" ;;
    *)       printf 'unknown area: %s\n' "$1" >&2; exit 2 ;;
  esac
}

areas="rust deny engine codegen conformance numerical docs"

# --- visibility: what was inspected ----------------------------------------
count="$(wc -l < "$changed" | tr -d '[:space:]')"
echo "=== Changed-area filter (workflow: ${workflow}) ==="
if [ -n "${BASE_SHA:-}" ]; then
  echo "diff base: ${BASE_SHA:0:7}..${HEAD_SHA:0:7}"
fi
echo "changed paths (${count}):"
sed 's/^/- /' "$changed"
top="$(cut -d/ -f1 "$changed" | sort -u | tr '\n' ' ' | sed 's/ *$//')"
echo "top-level directories: ${top:-<none>}"

# --- verdicts ---------------------------------------------------------------
guard_hit=0
if grep -qE "$(pattern_for ci)" "$changed"; then
  guard_hit=1
  echo "::notice::Workflow/filter self-modification detected; running all gates."
fi

rows=""
for area in $areas; do
  if [ "$guard_hit" -eq 1 ] || grep -qE "$(pattern_for "$area")" "$changed"; then
    verdict=true
  else
    verdict=false
  fi
  printf '%s=%s\n' "$area" "$verdict" >> "$out"
  if [ "$verdict" = true ]; then decision="**run**"; else decision="skip"; fi
  rows="${rows}| ${area} | ${decision} |
"
done

# --- visibility: step summary ----------------------------------------------
if [ -n "$summary" ]; then
  {
    echo "### Changed-area filter (${workflow})"
    echo
    echo "Changed paths (${count}):"
    if [ "$count" -le 50 ]; then
      sed 's/^/- /' "$changed"
    else
      head -50 "$changed" | sed 's/^/- /'
      echo "- ... and $((count - 50)) more"
    fi
    echo
    echo "Top-level directories: \`${top:-<none>}\`"
    echo
    echo "| Area | Verdict |"
    echo "| ---- | ------- |"
    printf '%s' "$rows"
    if [ "$guard_hit" -eq 1 ]; then
      echo
      echo "> Self-modification guard: the calling workflow or this filter was"
      echo "> changed, so **all** gates ran regardless of area matches."
    fi
  } >> "$summary"
fi
