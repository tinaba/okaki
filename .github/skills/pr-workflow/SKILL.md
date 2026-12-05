---
name: pr-workflow
description: Open, verify, merge, and clean up pull requests in the okaki repository following its actual conventions: conventional commits, verbatim PR template, docs governance (requirements.md is the sole normative input), CI gate interpretation, and squash-merge with branch deletion. USE FOR: any okaki pull-request lifecycle step from branch creation to merged main, stacking per-PR commits on an implementation-milestone branch, running the gate scripts (errors codegen, proto inventory, runbook and matrix validators) locally, deciding which self-validations to run before review, interpreting docs.yml/DOC-002 CI results, and gh CLI quirks in this repo. DO NOT USE FOR: judging design content or review dispositions (use the role skills: software-architect, cto, escalation-engineer, product-manager, principal-software-engineer) or for editing requirements.md without the DOC-002 traceability trio.
---

# Workflow: Pull request lifecycle (okaki)

End-to-end procedure for `github.com/tinaba/okaki`, distilled from the actual merges of the first design PRs.

## Ground rules

1. **`docs/requirements.md` is the single normative input.** Never edit it as a side effect of design or tooling work. A requirements change must include, **in the same PR**, the updated acceptance traces, affected tests, and a change-history entry (DOC-002; enforced by `scripts/pr_policy.sh` in CI). When requirements are untouched, the policy test exits 0 as "not applicable" — do not fake references to satisfy it.
2. **One concern per PR.** Design changes and tooling/skill additions get separate branches and separate PRs.
3. **CI is authoritative; role review is advisory.** Design discussion lands in `docs/design-review.md` records, not PR comment archaeology.

## Branches

- Copilot worktree branches are **app-managed**: rename via the provided rename tool, kebab-case, at most ~40 chars — the tool applies the user prefix (e.g. `tinaba-docs-…`), so literal `docs/...`-style names are not used. Never run `git branch -m` on them.
- For a second PR after the first merges, create a plain repo-local branch off the updated `main` in the same worktree:
  ```bash
  git fetch origin && git switch -c <kebab-name> origin/main --no-track
  ```

## Commit conventions (read `git log main` first — match reality)

- Conventional prefixes (`docs:`, `chore:`, `fix:` …) with an imperative summary.
- Body: what changed, why, and the record/requirement IDs (TF-*, EE-*, PM-*, PB-*, OD-*).
- Always end with the trailer:
  `Co-authored-by: Copilot App <223556219+Copilot@users.noreply.github.com>`
- Squash merges land on `main` as `<subject> (#N)`; do not rebase-merge or commit directly to `main`.

## Self-verify before opening the PR

Run on the actual diff, not the intention:

```bash
git --no-pager diff --stat                      # only the files you meant to touch
git diff --quiet docs/requirements.md           # true unless a DOC-002 change is intended
python3 scripts/validate_requirements.py docs/requirements.md --export build/requirements.json
# expect "errors: 0"; pre-existing warnings on main are acceptable — confirm they also fire on main
rm -rf build                                    # keep verification artifacts out of the tree
```

For cross-document work (design ↔ design-review), the record ID sets must match in **both** directions:

```bash
diff <(grep -o 'PB-[0-9]\+' docs/design.md | sort -u) \
     <(grep -o 'PB-[0-9]\+' docs/design-review.md | sort -u)
```

Also verify that every new section/decision identifier referenced in prose (e.g. `§10.4`, `OD-6`, `G1…G6`) actually resolves in the target document.

## Open the PR

- Copy `.github/PULL_REQUEST_TEMPLATE.md` **verbatim** into the body and fill every section; do not substitute a generic body. For documentation-only PRs check *Documentation only* and the *Not applicable (documentation only)* test line; leave the unit-test checkbox unchecked.
- "How Has This Been Tested?" must contain the **commands and their results** from the self-verify step above — evidence, not promises.
- ```bash
  gh pr create --title "<conventional subject>" --body-file /tmp/pr.md
  gh pr checks <n> --watch
  ```
- `docs.yml` gates: *Requirements lint and export*, *Analyze (python)/CodeQL*, *Requirement traceability policy (DOC-002)*. A `pending` check is a wait, not a failure; `gh pr checks` exits non-zero while anything is pending.

## Merge and cleanup

Per the owner's standing directive (2026-12-01, see project-manager skill),
milestone PRs are merged on PjM judgment once CI is green and review
dispositions are recorded — do not wait for per-PR owner authorization.
Outside that standing grant, merging still requires explicit authorization.

```bash
gh pr merge <n> --squash --delete-branch
gh pr view <n> --json state,mergedAt,mergeCommit   # expect state: MERGED + merge SHA
gh api repos/tinaba/okaki/git/refs/heads/<branch>  # expect 404: remote branch deleted
```

- `--delete-branch` prints "branch checked out in the current worktree; skipping local delete" — that is the **correct** outcome for the active Copilot worktree. Never `git worktree remove` or `git branch -D` the active session branch; the app owns that lifecycle.

## gh CLI quirks seen in this repo

- `gh pr view --json mergeMethod` → unknown-field error; use `gh api repos/tinaba/okaki/pulls/<n>` or `--json state,mergedAt,mergeCommit`.
- Disable pagers (`git --no-pager`, pipe to `cat`) in scripted contexts.
- Prefer the `gh` CLI over MCP GitHub tools for issues/PRs/workflows in this repo.

## Docs-governance patterns (PRs touching `docs/`)

- Bump the document header version and extend its **Change history** line for every applied round.
- Append new review rounds as new record series; never rewrite or renumber earlier rounds. When the trailing approval block no longer covers all rounds, label it (e.g. `Approval (Rounds 1–2 — v0.0.2)`) and append a new approval block for the current round.
- Keep the traceability surfaces in sync: `design.md` §17 trace rows and the Appendix C mapping tables must correspond 1:1 with the record IDs in `design-review.md`.
- Error codes are append-only and must appear in the registry plan (`docs/errors.yaml`) — if a round adds codes, say so in the review statistics.
- If an adjudication touches a requirements-level contract (e.g. process boundaries under requirements §3.1), the ruling must state that changing it requires a `requirements.md` amendment — and keep `requirements.md` byte-identical in the PR.

## Implementation-milestone commits (from M0)

- Inside a milestone, planned PRs may land as a **stack of per-PR commits** on the app-managed session branch before any PR is opened; each commit is self-contained, conventional-prefixed (`feat:`/`chore:`/`ci:` …), with the PR number in the subject (`feat(ci): … (PR-007)`), independently buildable, and with its gate evidence in the body.
- Gate scripts to run locally before each commit (they mirror `ci.yml`):
  ```bash
  cargo fmt --all -- --check
  cargo clippy --workspace --all-targets -- -D warnings
  cargo test --workspace
  cargo deny check
  /usr/bin/python3 scripts/gen_errors.py --check
  bash scripts/proto_inventory.sh | diff -q proto/descriptor-inventory.txt -
  /usr/bin/python3 scripts/check_runbooks.py
  /usr/bin/python3 scripts/validate_matrix.py
  ```
- Local environment quirks (macOS dev box):
  - `cargo`/`cargo-deny` need `$HOME/.cargo/bin:/opt/homebrew/bin` on PATH; `cargo-deny` comes from `brew install cargo-deny`.
  - There is **no `clang-tidy` Homebrew formula**; it ships with `llvm` (keg-only) at `/opt/homebrew/opt/llvm/bin/clang-tidy`.
  - `pyyaml` is installed only for `/usr/bin/python3` — run the gate scripts with it (`ci.yml` pip-installs with `--break-system-packages` on Ubuntu).
  - clang-tidy config keys must all be valid; an unknown key prints errors **but exits 0** — check the output, not just the status. Force failure policy on the CLI: `-warnings-as-errors='...' -p <build-dir>`, and exclude generated files (`-not -path '*/build/*'`).
  - `cargo deny` 0.22.x: no `yanked-warnings` key in `deny.toml`; allow `Unicode-3.0` (needed by `unicode-ident`).
- The certified-runner job (`[self-hosted, windows, x64, okaki-certified]`) is gated on `vars.CERTIFIED_CI == 'enabled'` plus `workflow_dispatch` so it stays inert until A-3 provisioning lands.
- Amend on a worktree branch can duplicate commits — after two amends, verify with `git log`; fix with `git reset --soft <parent>` and recommit.
