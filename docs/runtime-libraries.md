# Runtime Library Records

> PR-088 (OSS-004 / OSS-005) — every **direct** dependency of the Rust workspace
> and the C++ engine, recorded for release evidence. Design: `docs/design.md`
> §7 / §14.1. Requirements: `docs/requirements.md` Appendix A.2 (OSS-004/005).
>
> This document is **record-only**: it does not affect code, builds, or CI
> gates. Transitive dependencies are covered by `docs/sbom/rust.spdx.json`
> (172 packages) and are deliberately not enumerated here.

## Legend

- **Kind** — `normal` = production dependency; `dev` = **test-only**
  (`[dev-dependencies]`); `build` = build-time only (`[build-dependencies]`),
  not linked into a shipped binary.
- **Vendor** — upstream organization, where known. `docs/sbom/rust.spdx.json`
  lists every package's supplier as `Organization: unknown`, so a publisher
  that is not recorded in `Cargo.lock` or the SBOM is marked **ベンダー未確認**
  rather than guessed. Workspace crates are first-party (`okaki`,
  `tinaba/okaki`).
- **Version** — resolved version from `Cargo.lock` (root workspace, or
  `web/console/Cargo.lock` for the console workspace). Workspace crates are
  `0.0.0` (`[workspace.package]`).
- **Digest** — SHA-256 `checksum` from `Cargo.lock`. Workspace members have
  no checksum (`—`). vcpkg dependencies have no version pin in
  `engine/vcpkg.json` and are identified by the Git blob SHA of
  `ports/<name>/vcpkg.json` in the vcpkg registry
  (`microsoft/vcpkg`, resolved 2026-12-28).
- **Redistribution** — license and whether the library may be redistributed
  with okaki. Every record below is **Yes**: all licenses are in the
  `deny.toml` allowlist (OSI/OSD-approved permissive only, PR-087,
  `unused-allowed-license = "deny"`), consistent with
  `docs/sbom/THIRD-PARTY-NOTICES.md` (OSS-003). No library is bundled yet —
  all are obtained through crates.io or vcpkg; CUDA runtime, cuBLASLt, and
  NVML are required at runtime, not bundled (OSS-006 order). Per OSS-005, a
  library must not be bundled until its redistribution terms are confirmed
  by a record such as this one.

## How to update this document

1. Add or remove a direct dependency in a `Cargo.toml`
   (`[dependencies]` / `[dev-dependencies]` / `[build-dependencies]`), or a
   dependency in `engine/vcpkg.json`.
2. Run `cargo update -p <crate>` (or `cargo update`) and regenerate the
   SBOMs with `python3 scripts/gen_sbom.py`; read the resolved **version**
   and **checksum** from `Cargo.lock`.
3. Add one row per dependency to the table below, recording the vendor from
   the upstream project (mark ベンダー未確認 if it cannot be confirmed —
   do not guess), and confirm the license is in the `deny.toml` allowlist
   (add it, with a license review, if it is new).
4. Run `cargo deny check` and `python3 scripts/gen_sbom.py --check` before
   opening the PR. CI gates the SBOM drift; this document itself is not
   gated (documentation-only change).
5. Keep one row per (crate, kind): a crate used as both a normal and a
   `dev` dependency gets two rows, as `serde_json` and `uuid` do below.

## Rust — root workspace

| Library | Vendor | Version | Digest (SHA-256, `Cargo.lock`) | Redistribution | Kind |
|---|---|---|---|---|---|
| `axum` | hyperium | 0.8.9 | `31b698c5f9a010f6573133b09e0de5408834d0c82f8d7475a89fc1867a71cd90` | Yes — MIT | normal |
| `errors` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `fs2` | ベンダー未確認 | 0.4.3 | `9564fc758e15025b46aa6643b1b77d047d1a56a1aea6e01002ac0c7026876213` | Yes — MIT / Apache-2.0 | normal |
| `libc` | rust-lang | 0.2.191 | `65cd87c9a6d60536580b316ad985726104730a5151c99845f2490428ef91240a` | Yes — MIT or Apache-2.0 | normal |
| `okaki-admission-planner` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-config` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-credentials` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-observability` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-plan-digest` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-precheck` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-proto` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-registration` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-runtime-profile` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-staging` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `okaki-supervisor` | okaki | 0.0.0 | — (workspace member) | Yes — MIT | normal |
| `prost` | stepancheg | 0.13.5 | `2796faa41db3ec313a31f7624d9286acf277b52de526150b7e69f3debf891ee5` | Yes — Apache-2.0 | normal |
| `prost-build` | stepancheg | 0.13.5 | `be769465445e8c1474e9c5dac2018218498557af32d9ed057325ec9a41ae81bf` | Yes — Apache-2.0 | build |
| `rusqlite` | rusqlite | 0.41.1 | `da9bba6f3506135e120a6586df05be18b48d18896600646a4bec8f993d91a594` | Yes — MIT | normal |
| `serde` | serde-rs | 1.0.229 | `4148590afebada386688f18773da617792bf2ef03ffc1e4cbd2b1d45b023e0ba` | Yes — MIT or Apache-2.0 | normal |
| `serde_json` | serde-rs | 1.0.157 | `debc07d7854b58dfc9e9b75c1ed833dbc8fa7e5a1458fc0c7e33d217567eb9cc` | Yes — MIT or Apache-2.0 | normal |
| `serde_json` | serde-rs | 1.0.157 | `debc07d7854b58dfc9e9b75c1ed833dbc8fa7e5a1458fc0c7e33d217567eb9cc` | Yes — MIT or Apache-2.0 | dev (test-only) |
| `serde_yaml` | serde-rs | 0.9.34+deprecated | `6a8b1a1a2ebf674015cc02edccce75287f1a0130d394307b36743c2f5d504b47` | Yes — MIT or Apache-2.0 | normal |
| `sha2` | RustCrypto | 0.10.9 | `a7507d819769d01a365ab707794a4084392c824f54a7a6a7862f8c3d0892b283` | Yes — MIT or Apache-2.0 | normal |
| `thiserror` | dtolnay | 2.0.21 | `09e52cb86a36cede5cb101bf8908837b3e4c6e5e59fe7fd85c23fb56200d189e` | Yes — MIT or Apache-2.0 | normal |
| `tokio` | tokio-rs | 1.54.1 | `b52fd3255258d26fac7264ab5a76b53c13367136dc011d3d6ad4f8ed070396a3` | Yes — MIT | normal |
| `toml` | toml-rs | 0.8.23 | `dc1beb996b9d83529a9e75c17a1686767d148d70663143c7854d8b4a09ced362` | Yes — MIT or Apache-2.0 | normal |
| `tonic` | hyperium | 0.13.1 | `7e581ba15a835f4d9ea06c55ab1bd4dce26fc53752c69a04aac00703bfb49ba9` | Yes — MIT | normal |
| `tonic-build` | hyperium | 0.13.1 | `eac6f67be712d12f0b41328db3137e0d0757645d8904b4cb7d51cd9c2279e847` | Yes — MIT | build |
| `tower` | tokio-rs | 0.5.3 | `ebe5ef63511595f1344e2d5cfa636d973292adc0eec1f0ad45fae9f0851ab1d4` | Yes — MIT | dev (test-only) |
| `uuid` | uuid-rs | 1.29.3 | `3c14b15dffa2f4bd712103e857140aa04a4f2ff6e955c77d7eb8e53ee02a3b64` | Yes — Apache-2.0 or MIT | normal |
| `uuid` | uuid-rs | 1.29.3 | `3c14b15dffa2f4bd712103e857140aa04a4f2ff6e955c77d7eb8e53ee02a3b64` | Yes — Apache-2.0 or MIT | dev (test-only) |

## Rust — console workspace (`web/console/`)

A separate workspace with its own `Cargo.lock`; not part of the root
`cargo metadata` graph.

| Library | Vendor | Version | Digest (SHA-256, `web/console/Cargo.lock`) | Redistribution | Kind |
|---|---|---|---|---|---|
| `console_error_panic_hook` | rustwasm | 0.1.7 | `a06aeb73f470f66dcdbf7223caeebb85984942f22f1adb2a088cf9668146bbbc` | Yes — MIT / Apache-2.0 | normal |
| `gloo-net` | gloo-rs | 0.8.0 | `ca0d014b3eb3645bf8e44000afb0ed0faf33b42bec5f463fa9d233b7da45feac` | Yes — MIT / Apache-2.0 | normal |
| `gloo-timers` | gloo-rs | 0.4.1 | `a4460540da666acdb5722b2a62ac47d18f627fcfc0c728d04dc7226b3f6d40a7` | Yes — MIT / Apache-2.0 | normal |
| `leptos` | leptos-rs | 0.8.23 | `4b0f9f061ff585050a77e18b93a58d6c881c6785f473fc98924c4f77da50d891` | Yes — MIT / Apache-2.0 | normal |
| `serde_json` | serde-rs | 1.0.157 | `debc07d7854b58dfc9e9b75c1ed833dbc8fa7e5a1458fc0c7e33d217567eb9cc` | Yes — MIT or Apache-2.0 | normal |
| `wasm-bindgen` | rustwasm | 0.2.131 | `18e5f814917065b8ddd19846d13f505774b4a5467eecb0bbe8d4b09212855868` | Yes — MIT / Apache-2.0 | normal |
| `web-sys` | rustwasm | 0.3.108 | `9c9d4be7b2cd23cc3846041f92aad9858065ac34a8c384770c82e5f6a5a2f937` | Yes — MIT / Apache-2.0 | normal |

## C++ engine (`engine/vcpkg.json`)

| Library | Vendor | Version | Digest (vcpkg registry blob SHA) | Redistribution | Kind |
|---|---|---|---|---|---|
| `grpc` | grpc | unpinned (vcpkg manifest) | `81b059e0b210c49bcfd4344e4ecf485502d3fa0f` | Yes — Apache-2.0 | normal |
| `protobuf` | google | unpinned (vcpkg manifest) | `c83c5df0c96baf42f878058c8c90e019a8545ee8` | Yes — BSD-3-Clause | normal |
| `yaml-cpp` | jbeder | unpinned (vcpkg manifest) | `4df63a008ba9061943e0512cdeb5574f52db07cb` | Yes — MIT | normal |

Notes on the C++ records:

- `engine/vcpkg.json` lists only the three dependency names; the vcpkg
  registry resolves each to a baseline commit. The digests above are the
  Git blob SHAs of `ports/<name>/vcpkg.json` in `microsoft/vcpkg` as
  resolved 2026-12-28. They are registry identifiers, not package
  checksums — the manifest itself carries no checksum.
- All three are permissive-licensed and redistributable; none is bundled
  (the engine links them through the vcpkg-installed tree). CUDA,
  cuBLASLt, and NVML are **not** vcpkg dependencies and have no record
  here: they are OS/driver-provided (OSS-006, distribution order 1) and
  are covered by the compatibility matrix, not by a Runtime Library
  Record.

## Notes

- **Count.** 38 records: 31 in the root workspace (29 unique crates, with
  `serde_json` and `uuid` each used as both normal and dev dependencies),
  7 in the console workspace (`serde_json` shared with the root
  workspace), and 3 vcpkg dependencies. 35 unique library names in total.
- **Consistency.** Licenses agree with the `deny.toml` allowlist and with
  `docs/sbom/rust.spdx.json` (generated by `scripts/gen_sbom.py` from
  `cargo metadata`); the vcpkg SBOM is `docs/sbom/vcpkg.spdx.json`.
  Distribution order and the license policy follow
  `docs/sbom/THIRD-PARTY-NOTICES.md`.
- **`serde_yaml` is deprecated upstream.** Its 0.9.x line is the last
  maintained release; the record is kept because the workspace still
  depends on it, and any replacement must get a fresh record and license
  review before landing.
