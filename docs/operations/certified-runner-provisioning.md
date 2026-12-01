# Certified 3090 Runner Provisioning (A-3)

Status: **approved 2026-12-01 (project owner)** — provisioning may start now.
Owner: PjM. Technical support: EE (diagnosability), PSE (CI integration).
Deadline: runner must produce REL evidence from M13 (plan §1 A-3); nightly
smoke starts M2 (risk R-2); this document only needs the runner *available*
and fingerprinted first.

## 1. Host requirements

- Dedicated Windows 11 x64 machine (23H2 or later build, recorded at setup).
- NVIDIA GeForce RTX 3090 (24 GB) as the only GPU; no other GPU vendor
  devices; monitor-less operation allowed but display topology must be
  recorded (headless/RDP state per EE display-topology findings).
- Admin access for setup only; daily CI runs execute as a dedicated
  non-admin service account where possible.
- No general-purpose software on the host beyond the pinned toolchain below.

## 2. Toolchain (pin every version; record in the fingerprint)

| Component | Requirement |
|---|---|
| NVIDIA driver | Pin a specific driver version; upgrades only after a full re-certification run |
| CUDA toolkit | Version pinned at first successful certified build; recorded |
| Visual Studio 2022 | Desktop C++ workload, MSVC pinned via `vcvars` output |
| CMake | >= 3.29, on PATH |
| vcpkg | Pinned commit; `VCPKG_ROOT` set as a runner environment variable |
| Git for Windows, PowerShell 7 | Current LTS |

## 3. GitHub runner setup

1. Create a dedicated machine user (e.g. `okaki-ci`) used only for the runner service.
2. Download and install the self-hosted runner for the `tinaba/okaki` repository as a **Windows service**.
3. Apply labels: `self-hosted`, `windows`, `x64`, `okaki-certified`.
   The `ci.yml` certified job is gated on `vars.CERTIFIED_CI == 'enabled'` and
   `workflow_dispatch`; it stays inert until step 6.
4. Set the runner machine's environment variables: `VCPKG_ROOT`, pinned CUDA
   `bin`/`lib` on PATH. Service restart required for the service to see them.
5. Security: runner has repository-only scope (no org secrets), loopback-only
   exposure, no inbound firewall rules. No artifacts containing user data are
   ever uploaded; certified runs upload only build outputs and fingerprint JSON.

## 4. Environment fingerprint (feeds A-3 / PR-082)

On each run (and manually at setup) record:

```json
{ "os_build": "…", "driver_version": "…", "cuda_version": "…",
  "msvc_version": "…", "vcpkg_commit": "…", "gpu_name": "RTX 3090",
  "display_topology": "headless|RDP|monitor", "recorded_at": "ISO-8601" }
```

- Store the setup fingerprint as the baseline for `schema/compatibility.yaml`
  certification entries.
- Any field change vs. the baseline invalidates `certified` labels and requires
  re-running the certification job before matrix values may be flipped from
  `pending-certified-testing` to certified (validator rule).

## 5. Smoke validation before enabling

1. Run `workflow_dispatch` on the certified job with `CERTIFIED_CI` unset —
   expect the guard to skip (proves the gate).
2. Set `vars.CERTIFIED_CI=enabled`; dispatch the job — expect build + ctest +
   CUDA smoke on the 3090, exit green.
3. Repeat the dispatch two consecutive days manually; only then schedule
   nightlies from M2 when the harness lands.

## 6. Done criteria for "provisioning started"

- Runner registered and reachable (labels match) — prerequisite
- Baseline fingerprint recorded — prerequisite
- One green `workflow_dispatch` certified run — prerequisite
- `vars.CERTIFIED_CI=enabled` set on the repository
- Fingerprint baseline committed under the certification evidence location
  agreed with PSE at integration time (PR-082 will automate collection)
