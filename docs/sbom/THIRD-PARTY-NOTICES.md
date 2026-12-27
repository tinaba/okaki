# Third-party notices (OSS-003)

Generated SBOMs (PR-087, OSS-002) — regenerate, never hand-edit:

- `rust.spdx.json` — every Rust package in `Cargo.lock` (SPDX 2.3), from `cargo metadata`
  via `scripts/gen_sbom.py`.
- `vcpkg.spdx.json` — every `engine/vcpkg.json` dependency (gRPC, protobuf, yaml-cpp).

Regenerate with `python3 scripts/gen_sbom.py`; the CI `codegen-drift` job gates drift
with `python3 scripts/gen_sbom.py --check`.

## Distribution order (OSS-006)

1. Operating-system / driver-provided library — prefer it; never bundle a copy.
   (CUDA runtime, cuBLASLt, NVML are required at runtime, not bundled.)
2. Official runtime installation — require it when an official install exists.
3. Verified redistributable runtime — bundle only after a Runtime Library Record
   confirms redistributability and license review passes.
4. Reject unverified bundling — anything else is rejected, not bundled silently.

## License policy

`cargo deny` (`deny.toml`) hardens the baseline: OSI/OSD-approved permissive licenses
only, advisories block, wildcards denied, and (PR-087) unused license allowlist entries
fail (`unused-allowed-license = "deny"`). Every package in the SBOM must carry a license
in the allowlist; `cargo deny check` is the enforcement gate.
