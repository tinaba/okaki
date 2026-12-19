# AGENTS.md — okaki

Guidance for AI coding agents (and humans) working in this repository.
Normative language for specs and code comments is English (requirements §1.2).

## Repository overview

**okaki** is a local-first LLM inference engine for consumer GPUs, built around a strict
control plane, deterministic admission planning, and an audited runtime model. The first
certified target is **Windows 11 x64 + one NVIDIA RTX 3090 (CUDA/cuBLASLt/NVML)**, running
**GGUF** models with **loopback-only** network exposure and one active model instance.

### Architecture at a glance

Two-process topology (design §2):

| Binary | Language | Role |
|---|---|---|
| `okakid` | Rust | Control-plane daemon: spawns/supervises exactly one engine; hosts the OpenAI- and Anthropic-compatible inference APIs, management API, model registry & acquisition, audit log, metrics, and diagnostics. Binds loopback only. |
| `okaki-engine` | C++20 | Runtime Core + NVIDIA backend adapter as a failure-isolated worker. Validates the environment against a machine-readable compatibility matrix (fail-closed into `COMPAT_FAIL_CLOSED`), owns all NVML access, exposes gRPC on an ephemeral loopback port guarded by a per-instance token. |
| `okakictl` | Rust | Administration CLI; thin client of the management API, no privileged in-process path. |

Key invariants to respect when changing code:

- **Fail closed**: compatibility, admission, quality policy, and security config never degrade silently.
- **Control-plane survivability**: engine death must never take down health, admin, or diagnostics; `/readyz` answers from a cached snapshot only.
- **Vendor isolation**: CUDA/vendor types stay inside the backend adapter; the runtime core is vendor-neutral (ARC-003/004).
- **NVML single ownership**: only `okaki-engine` links NVML; the control plane consumes the engine's `Snapshot`/`Health` responses.
- **No silent semantic change** under any runtime profile (RT-QI-*).

### Repository layout

- `apps/okakid/` — control-plane process; `apps/okakictl/` — admin CLI
- `crates/` — shared Rust crates (`errors`, `api-types`, `config`, `paths`, `proto`, `supervisor`)
- `engine/` — C++20 runtime under its own CMake/vcpkg toolchain (see `engine/README.md`)
- `proto/` — gRPC/protobuf definitions + generated descriptor inventory
- `schema/` — compatibility matrix, capability, and error-code registry (`schema/errors.yaml`)
- `docs/` — `requirements.md` (the single normative input), `design.md`, `development-plan.md`, runbooks, references, and `agent-guidelines/` (agent session governance, see below)
- `scripts/` — governance/CI gate scripts (validation, codegen, runbook checks)
- `tests/conformance/` — independent conformance vector suite (REF-008, A-5); format in
  `tests/conformance/README.md`, runner `tests/conformance/run_conformance.py`

### Status & process

Milestones M0 (governance/foundation), M1 (control-plane shell), and M2 (engine bootstrap +
compatibility gate) are complete; **M3 (model ingest: GGUF loader, tokenizer, chat templates)**
is next. Work is decomposed in `docs/development-plan.md`; requirement IDs (e.g. `RT-COMP-003`,
`ARC-002`) are the traceability currency — reference them in commits and PRs.

### Progress tracking: GitHub Issues

Task and progress management lives in GitHub **Issues** and **Milestones**, not in the planning
documents (`docs/development-plan.md` §11 is the normative description of the scheme):

- **Milestones** `M3` … `M14` carry each milestone's goal, exit criteria, acceptance scenarios,
  and dependencies, plus live open/closed counts.
- **Epic issues** `[Mn] <milestone name>` are the parents of that milestone's work and carry the
  milestone sign-off sequence.
- **Task issues** `PR-0NN: …` are one per planned pull request; the plan row's requirement and
  design references are in the issue body. Reference the issue from the PR (`Refs #<n>`, or
  `Closes #<n>` when the issue is the whole PR).
- **Labels**: exactly one `area:*` (`control-plane`, `engine`, `api`, `model`, `admin`,
  `console`, `observability`, `performance`, `release`, `governance`, `security`) and one
  `type:*` (`epic`, `task`, `spike`, `decision`, `docs`, `blocked`) per issue, plus a milestone
  whenever the work belongs to one.
- **Dependencies** use GitHub's native *blocked by* / *blocks* so the critical path is readable
  from the issue graph.
- Work that is not already covered by an issue gets an issue first. Use `.github/ISSUE_TEMPLATE/`
  so new issues stay consistent with this scheme. Normative behaviour still comes from
  `docs/requirements.md` and `docs/design.md`; an issue never overrides them, and a found
  ambiguity becomes a `type:decision` issue tied to an open-decision entry (`docs/design.md` §16).

`docs/requirements.md` is **frozen normative input**: never edit it as a side effect. A
requirements change must include, in the same PR, the updated acceptance traces, affected tests,
and a change-history entry (DOC-002, enforced in CI), with the affected requirement IDs in the
PR title or body.

## Agent session guidelines

Session-level operational guidelines for agents working in this repository live in
[`docs/agent-guidelines/`](docs/agent-guidelines/README.md) (v1.1 draft). They use a three-layer
structure — keep instructions minimal and load the smallest relevant set:

- **L1 — Core**: the rules below; always in effect for routine, reversible repository work.
- **L2 — Task rules**: load only the file matching the activity
  ([`session.md`](docs/agent-guidelines/session.md),
  [`delegation.md`](docs/agent-guidelines/delegation.md),
  [`model-selection.md`](docs/agent-guidelines/model-selection.md),
  [`quality.md`](docs/agent-guidelines/quality.md),
  [`approval.md`](docs/agent-guidelines/approval.md),
  [`handoff.md`](docs/agent-guidelines/handoff.md)).
- **L3 — Reference**: [`reference/policy.md`](docs/agent-guidelines/reference/policy.md),
  acceptance tests, and templates; load only for audit, exception, policy interpretation, or
  acceptance-test work — not as normal-task context.

### Core rules (L1)

1. Work only within the user's stated objective, repository scope, and acceptance criteria. Ask
   only when a missing decision would materially change the result.
2. Inspect before editing. Preserve unrelated work and never discard, overwrite, or rewrite
   existing changes without explicit authorization.
3. Make the smallest coherent change. Do not silently change requirements, public behavior,
   interfaces, security posture, or data contracts.
4. Use the repository's established tools and conventions. Keep generated files, dependencies,
   and configuration changes intentional and reviewable.
5. Validate the change with the narrowest relevant checks, then run broader checks when risk
   warrants. Never hide, weaken, or misrepresent a failing check.
6. Stop unproductive repetition. After two materially similar failed attempts, record the
   evidence, change the approach, or escalate the blocker.
7. Obtain human approval before an irreversible, externally visible, security-sensitive,
   production, financial, legal/compliance, credential, permission, or destructive action.
8. Record the result: files changed, checks run, failures or limitations, assumptions, approvals,
   and remaining work.
9. When delegating, give each worker a bounded scope, inputs, output contract, and non-overlapping
   ownership. Integrate and verify delegated work before accepting it.
10. A delegated agent should use the parent session's model or approved routing policy. Do not
    make an unapproved model or routing change.

### Load only when relevant (L2 triggers)

| Trigger | Additional instructions |
|---|---|
| Starting, pausing, resuming, or recovering work | [`session.md`](docs/agent-guidelines/session.md) |
| Subagents, parallel work, or worktrees | [`delegation.md`](docs/agent-guidelines/delegation.md) |
| Model choice, inheritance, fallback, or routing | [`model-selection.md`](docs/agent-guidelines/model-selection.md) |
| Tests, reviews, benchmarks, or release readiness | [`quality.md`](docs/agent-guidelines/quality.md) |
| Approval, exception, elevated risk, or authority question | [`approval.md`](docs/agent-guidelines/approval.md) |
| Handoff, archival, or continuation by another agent | [`handoff.md`](docs/agent-guidelines/handoff.md) |

Before reporting completion, confirm that the requested outcome exists, relevant checks were run,
no known failure is concealed, and the summary distinguishes completed work from unresolved
limitations.

## Development guidelines

### Toolchains and enforced style

- **Rust**: stable toolchain (see `rust-toolchain.toml`), edition 2021, `rustfmt`
  (`max_width = 100`), Clippy MSRV 1.85. CI runs with `-D warnings`.
- **C++**: C++20 (MSVC `/W4 /permissive-` on Windows; Clang-compatible for CI), built with
  CMake + vcpkg manifest mode (`engine/vcpkg.json`). clang-tidy gates `bugprone-*`,
  `performance-*`, `portability-*`, `misc-definitions-in-headers` as errors.
- **Dependencies**: `cargo deny` enforces an allowlist of permissive OSI licenses, blocks
  advisories, denies wildcard/unknown-registry deps. Adding a dependency requires license review.

### Mandatory rules to prevent compilation errors

1. **Never guess APIs or signatures.** Before using external crates/libraries or existing
   structs, classes, and functions, read the relevant source files, headers, `Cargo.toml`,
   or `CMakeLists.txt` to verify exact definitions and versions.
2. **Strict ownership & type safety (Rust):** avoid unnecessary `.clone()`/`.unwrap()`;
   adhere to borrowing rules and handle `Result`/`Option` properly. Verify exact trait bounds
   and generic signatures before implementing.
3. **Header hygiene & memory safety (C++):** double-check required `#include` directives
   (standard and project headers); avoid raw pointer ownership — follow RAII with smart
   pointers (`std::unique_ptr`, `std::shared_ptr`) and standard containers.

### Post-implementation self-verification (mandatory)

After modifying code, run the relevant checks and resolve **all** errors before reporting
completion. Fix root causes, not symptoms — no superficial casts or suppressions.

    # Rust (workspace)
    cargo fmt --all -- --check
    cargo clippy --workspace --all-targets -- -D warnings
    cargo test --workspace

    # C++ engine
    cmake -S engine -B build -DOKAKI_BACKEND_CUDA=ON
    cmake --build build
    ctest --test-dir build --output-on-failure

    # Governance / codegen gates (match CI; run the ones touching your area)
    python3 scripts/gen_errors.py --check          # error-registry codegen drift
    bash scripts/proto_inventory.sh                # proto descriptor inventory drift
    python3 scripts/check_runbooks.py              # runbook link integrity
    python3 scripts/validate_matrix.py             # compatibility/capability schema
    python3 scripts/check_no_remote_code.py        # remote-code absence (RT-MOD-007)
    python3 scripts/validate_requirements.py docs/requirements.md --export build/requirements.json

    # Conformance vectors (whenever tests/conformance/, schema/, or docs/references/ changes)
    python3 tests/conformance/run_conformance.py --self-test

Pre-existing warnings on `main` are acceptable; confirm they also fire on `main`. Clean up
temporary artifacts (e.g. `build/`) afterwards.

## Review guidelines

Adapted from widely adopted practices: Google's eng-practices / *Software Engineering at
Google* code review guidance, the Microsoft Engineering Playbook ("review early, review
often"; critique the code, not the person), the Chromium and LLVM code review checklists,
the C++ Core Guidelines, and the Rust API Guidelines. Repository rules (this file, `docs/`,
CI) take precedence on conflict.

### Process

1. **Review early, review often.** Push small, complete, testable changes; start review
   before the change is "big and finished".
2. **One concern per PR.** Design changes, tooling changes, and feature work get separate PRs
   (repo ground rule). Aim for roughly 400 or fewer changed lines; if it grows past a single
   reviewable intent, split it.
3. **The bar is "code health improves".** Approve changes that improve overall health even if
   imperfect; never block on subjective style, and never lower the bar under time pressure.
4. **CI is authoritative; comments are advisory.** A review comment does not have to be
   obeyed if it conflicts with a spec, a CI gate, or a recorded design decision — resolve
   the conflict in the thread and, for design questions, in `docs/design-review.md`.
5. **Author resolves.** Only the reviewer who raised a thread (or after CI + agreement) marks
   it resolved. Reply with evidence; do not go silent.
6. **Respond within one working day** where possible; a stale review is a blocked PR. If the
   reviewer is unavailable, escalate to the module owner.

### What reviewers check (in priority order)

1. **Correctness & design** — Does it do what the requirement says? Is the design consistent
   with `docs/design.md`, the fail-closed principle, and the process/security invariants
   above? Wrong behavior, silent degradation, and spec drift are blocking.
2. **Requirements traceability** — the PR references the requirement ID(s) it implements or
   changes; behavior changes are reflected in acceptance scenarios/tests where applicable.
   The PR also references the task issue that tracks it (`Refs #<n>`, or `Closes #<n>` when the
   issue is the whole PR); unplanned work should already have an issue.
3. **Safety-relevant logic** — admission, compatibility, memory budgeting, token/auth
   handling, loopback binding, shutdown and restart paths get extra scrutiny; these are the
   fail-closed surfaces.
4. **Tests** — new behavior covered where practical; tests assert observable behavior, not
   implementation details; before/after measurements included for performance or memory
   changes (PR template).
5. **Complexity & maintainability** — simpler alternatives preferred; dead code removed;
   complexity kept in the right place (vendor types stay in the backend adapter).
6. **Memory, concurrency, numeric correctness (C++/engine)** — object lifetime and ownership,
   data races, CUDA stream/async-transfer ordering; numerical tolerance claims backed by tests.
7. **API & interface stability** — public surfaces match the stable error/status code
   registry; breaking changes documented with migration guidance; proto changes regenerate
   the descriptor inventory in the same PR.
8. **Docs, naming, style** — docs/comments updated; naming follows existing conventions.
   Style-only opinions are tool-enforced (`cargo fmt`, clang-tidy) — such review comments are
   `nit:` and non-blocking.

### Comment conventions

- Critique the code, never the person; ask questions instead of asserting when unsure.
- Prefix optional suggestions with `nit:`; mark blocking issues explicitly and tie them to a
  requirement, an invariant, or a demonstrated defect.
- Provide evidence: failing command output, a spec citation, or reproduction steps.
- Take long back-and-forth offline (call/doc), then record the decision in `docs/` — not in
  a PR comment thread.

### Reviewer responsibilities

- Anyone may review; the module owner has final say on design within their area.
- Reviewers verify, not just read: run the tests/commands where feasible on the diff.
- If a change is below the bar, say exactly what would make it approvable; if it is fine but
  unfinished, approve the increment when it is safe to land ("best code you can approve now").
