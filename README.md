# okaki

Local-first inference engine for consumer GPUs, with a strict control-plane, admission
planning, and audited runtime model.

## Current status

The repository is currently in the M0 foundation-and-governance milestone. The core M0
artifacts are in place, but the product is not yet a runnable control plane or inference
runtime.

Completed M0 scope includes:

- Rust workspace scaffold for the control-plane and administration CLI
- CMake/vcpkg scaffold for the C++ engine toolchain
- protocol schemas and generated bindings for the runtime interfaces
- shared error-code registry and generated constants
- governance docs, runbook structure, and reference records
- CI gating for formatting, linting, codegen drift, and requirements validation
- compatibility/capability schema definitions for future runtime validation

The project is currently between M0 and M1: the shell, engine bootstrap, compatibility
checks, model ingest, and actual inference paths are still to be implemented in subsequent
milestones.

## Project intent

Okaki is designed to run local LLM inference on a certified NVIDIA GPU while keeping the
control plane, admission decisions, audit trail, and diagnostics separate from vendor-specific
runtime code. The first certified baseline is a Windows 11 x64 + RTX 3090 configuration with
CUDA/cuBLASLt/NVML, using GGUF models and loopback-only exposure.

## Repository layout

- `apps/okakid/` — control-plane process scaffold
- `apps/okakictl/` — administration CLI scaffold
- `crates/` — shared Rust crates (`errors`, `api-types`, `config`, `proto`)
- `engine/` — C++ runtime and backend code under its own CMake toolchain
- `proto/` — protocol definitions and generated artifacts
- `schema/` — compatibility, capability, and registry schemas
- `docs/` — requirements, development plan, runbooks, and reference records
- `scripts/` — validation and governance scripts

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
The current milestone is M0, followed by M1 (control-plane shell), M2 (engine bootstrap and
compatibility gate), M3 (model ingest), and later execution and serving milestones.

## Development

This repository is a workspace that intentionally separates the Rust control-plane side from
its C++ engine/toolchain. The current implementation is a realistic M0 scaffold rather than a
production-ready runtime.
