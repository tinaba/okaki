# okaki

Local-first inference engine for consumer GPUs, with a strict control-plane, admission
planning, and audited runtime model.

## Current status

The repository has completed the M0 foundation-and-governance work, the M1 control-plane
shell, and the M2 engine bootstrap and compatibility gate. The two-process topology is now
real: `okakid` spawns and supervises exactly one `okaki-engine` instance over a
token-authenticated loopback gRPC connection, validates the environment against a
machine-readable compatibility matrix (fail-closed into `COMPAT_FAIL_CLOSED`), reflects
engine health in `/readyz` from a cached snapshot only, and applies a restart policy with
exponential backoff, a 15-minute budget, and audited, confirm-gated quarantine reset.

Completed M0 + M1 scope includes:

- Rust workspace scaffold for the control-plane and administration CLI
- CMake/vcpkg scaffold for the C++ engine toolchain
- protocol schemas and generated bindings for the runtime interfaces
- shared error-code registry and generated constants
- governance docs, runbook structure, and reference records
- CI gating for formatting, linting, codegen drift, and requirements validation
- compatibility/capability schema definitions for future runtime validation
- strict config parsing and default-path bootstrap for `okakid`
- loopback-only bind enforcement and single-instance startup locking
- audit log storage with append/chained integrity metadata
- health, ready, and version endpoints with correlation and certification headers

Completed M2 scope includes:

- `okaki-engine` bootstrap: gRPC on an ephemeral loopback port with per-instance token auth
  and a fail-closed startup handshake
- compatibility evaluation against the machine-readable matrix with `COMPAT_FAIL_CLOSED`
  state (health stays observable while model load is disabled)
- dynamic NVML probe as the sole GPU coupling, with `Health`/`Snapshot` telemetry
- `okaki-supervisor` Rust crate: spawn with instance token, heartbeat hang detection,
  lifecycle states, last-known-good snapshot cache, worker lease and orphan reaping
- `/readyz` and `GET /admin/v1/status` mapped from the cached engine snapshot only
- restart policy with exponential backoff, 15-minute budget, quarantine, boot-window
  exclusion, and audited confirm-gated `POST /admin/v1/engine/reset`
- graceful shutdown order engine → control plane, with pre-spawn binary probe

The project is now positioned to advance to the M3 model ingest milestone (GGUF loader,
tokenizer, and chat-template subset).

Live task and progress state is tracked in [GitHub Issues and Milestones](https://github.com/tinaba/okaki/issues?q=is%3Aopen),
not in this file. See [Milestone roadmap](#milestone-roadmap) below.

## Project intent

Okaki is designed to run local LLM inference on a certified NVIDIA GPU while keeping the
control plane, admission decisions, audit trail, and diagnostics separate from vendor-specific
runtime code. The first certified baseline is a Windows 11 x64 + RTX 3090 configuration with
CUDA/cuBLASLt/NVML, using GGUF models and loopback-only exposure.

## Repository layout

- `apps/okakid/` — control-plane process scaffold
- `apps/okakictl/` — administration CLI scaffold
- `crates/` — shared Rust crates (`errors`, `api-types`, `config`, `paths`, `proto`, `supervisor`)
- `engine/` — C++ runtime and backend code under its own CMake toolchain
- `proto/` — protocol definitions and generated artifacts
- `schema/` — compatibility, capability, and registry schemas
- `docs/` — requirements, development plan, runbooks, and reference records
- `scripts/` — validation and governance scripts
- `tests/conformance/` — independent conformance vector suite and its runner (REF-008)

## Requirements and governance

Requirements are defined in [`docs/requirements.md`](docs/requirements.md), and the project
uses CI enforcement from [`.github/workflows/docs.yml`](.github/workflows/docs.yml) to keep
that specification authoritative.

The main governance checks are:

- `python3 scripts/validate_requirements.py docs/requirements.md --export build/requirements.json`
  validates requirement IDs, P0 wording, placeholders, English-only text, and acceptance-table
  schemas before exporting machine-readable metadata.
- Pull requests changing the requirements specification must include the affected requirement
  IDs in the title or body to keep traceability reviewable.

## Milestone roadmap

The project plan is documented in [`docs/development-plan.md`](docs/development-plan.md).
Milestones M0–M2 are complete (foundation, control-plane shell, engine bootstrap and
compatibility gate). The next milestone is M3 (model ingest), followed by the admission
planner, execution core, and serving engine milestones.

Progress is managed in GitHub, per [`docs/development-plan.md` §11](docs/development-plan.md#11-issue-tracking):

- **Milestones** [`M3` … `M14`](https://github.com/tinaba/okaki/milestones) carry each
  milestone's goal, exit criteria, acceptance scenarios, and dependencies, plus live open/closed
  counts.
- **Epic issues** `[M3]`…`[M14]` are the parents of that milestone's work.
- **Task issues** `PR-0NN: …` are one per remaining planned pull request, and carry the
  requirement and design references for that plan row.
- **Cross-cutting issues** cover work the plan does not decompose into a single pull request
  (certified runner, conformance-vector corpus, Windows CUDA build verification, certified
  matrix versions, pre-release security review).
- **Dependencies** use GitHub's native *blocked by* / *blocks*, so the critical path is readable
  from the issue graph.

Start from the [open issues](https://github.com/tinaba/okaki/issues?q=is%3Aopen) or the
[M3 epic](https://github.com/tinaba/okaki/issues/23) for the next unit of work. The planning
documents describe *what* is built and *why*; they do not restate the task list.

## Development

This repository is a workspace that intentionally separates the Rust control-plane side from
its C++ engine/toolchain. The current implementation is a supervised two-process control
plane with a real engine bootstrap and compatibility gate, but it is not yet a
production-ready inference runtime: model loading and token generation arrive with later
milestones (M3+). See [`engine/README.md`](engine/README.md) for the engine/supervisor
contract and build instructions.
