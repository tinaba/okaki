# Runtime Library Records (A.2 shape, OSS-004)

One record per planned runtime dependency. Field values that require
packaging or measurement (hashes, driver floors) are marked `pending-…`
with the milestone that will fill them; nothing pending may be shipped.
License values are *observations* at the stated revision (REF-005); legal
review is required before first redistributable build (M2 packaging gate).

```yaml
library_name: axum
vendor: tokio-rs
version: "pinned at first use (M1); latest observed at review: axum-v0.8.9"
source_url: https://github.com/tokio-rs/axum
binary_source: crates.io
license_type: "MIT (observed via GitHub license detection at 216d1ae, 2026-12-01)"
redistributable: true
redistribution_terms: "ship MIT notice text in third-party notices (legal review at M2)"
runtime_dependency: tokio
driver_dependency: none
supported_devices: [n/a]
minimum_driver_version: n/a
package_sha256: pending-bundling (M2 packaging + SBOM)
export_control_notes: none known; legal review pending
notice_required: true
sbom_component_id: pending-sbom (M2)
reviewer: PSE (M0 review)
reviewed_at: 2026-12-01
```

```yaml
library_name: tokio
vendor: tokio-rs
version: "pinned at first use (M1); latest observed at review: tokio-1.54.1"
source_url: https://github.com/tokio-rs/tokio
binary_source: crates.io
license_type: "MIT (observed via GitHub license detection at bc38d82, 2026-12-01)"
redistributable: true
redistribution_terms: "ship MIT notice text in third-party notices (legal review at M2)"
runtime_dependency: none
driver_dependency: none
supported_devices: [n/a]
minimum_driver_version: n/a
package_sha256: pending-bundling (M2 packaging + SBOM)
export_control_notes: none known; legal review pending
notice_required: true
sbom_component_id: pending-sbom (M2)
reviewer: PSE (M0 review)
reviewed_at: 2026-12-01
```

```yaml
library_name: tonic
vendor: grpc-rust (formerly hyperium)
version: "pinned at first use (M1); releases API latest tag is a sub-crate tag (tonic-web-v0.14.9); main-crate release verified at pin time"
source_url: https://github.com/grpc/grpc-rust
binary_source: crates.io
license_type: "MIT (observed via GitHub license detection at 225940c, 2026-12-01)"
redistributable: true
redistribution_terms: "ship MIT notice text in third-party notices (legal review at M2)"
runtime_dependency: tokio, hyper, prost
driver_dependency: none
supported_devices: [n/a]
minimum_driver_version: n/a
package_sha256: pending-bundling (M2 packaging + SBOM)
export_control_notes: none known; legal review pending
notice_required: true
sbom_component_id: pending-sbom (M2)
reviewer: PSE (M0 review)
reviewed_at: 2026-12-01
```

```yaml
library_name: rusqlite
vendor: rusqlite project
version: "pinned at first use (M1); latest observed at review: v0.43.0"
source_url: https://github.com/rusqlite/rusqlite
binary_source: crates.io (bundles SQLite C sources when bundled feature is used)
license_type: "MIT (observed via GitHub license detection at 3040c17, 2026-12-01); bundled SQLite is public domain — verify bundled version notice at pin time"
redistributable: true
redistribution_terms: "ship MIT notice for rusqlite plus public-domain statement for bundled SQLite (legal review at M2)"
runtime_dependency: none (bundled SQLite build)
driver_dependency: none
supported_devices: [n/a]
minimum_driver_version: n/a
package_sha256: pending-bundling (M2 packaging + SBOM)
export_control_notes: none known; legal review pending
notice_required: true
sbom_component_id: pending-sbom (M2)
reviewer: PSE (M0 review)
reviewed_at: 2026-12-01
```

```yaml
library_name: RustCrypto crates
vendor: RustCrypto organisation
version: "per-crate, selected at first use (M1 audit-chain hashing and TLS); no org-wide version exists"
source_url: https://github.com/RustCrypto
binary_source: crates.io
license_type: "unverified (org profile repositories show no root LICENSE detection; per-crate license text must be verified for each crate before use — REF-005 blocks any compatibility label until then)"
redistributable: pending-license-verification (per crate)
redistribution_terms: "determined per crate after license verification (M1, before first bundling)"
runtime_dependency: varies per crate
driver_dependency: none
supported_devices: [n/a]
minimum_driver_version: n/a
package_sha256: pending-bundling (M2 packaging + SBOM)
export_control_notes: cryptographic primitives — export-control classification required before redistribution (legal review at M2)
notice_required: true
sbom_component_id: pending-sbom (M2)
reviewer: PSE (M0 review)
reviewed_at: 2026-12-01
```

```yaml
library_name: gRPC
vendor: gRPC project (CNCF)
version: "protocol used via tonic; gRPC core not linked — latest observed release at review: v1.86.0"
source_url: https://github.com/grpc/grpc
binary_source: none shipped (wire protocol implemented by tonic; no gRPC core binaries in okaki)
license_type: "Apache-2.0 (observed via GitHub license detection at 32b425a, 2026-12-01)"
redistributable: n/a (no binaries shipped)
redistribution_terms: n/a (no binaries shipped; protocol use requires no license compliance)
runtime_dependency: none
driver_dependency: none
supported_devices: [n/a]
minimum_driver_version: n/a
package_sha256: n/a (no binaries shipped)
export_control_notes: none known
notice_required: false
sbom_component_id: n/a
reviewer: PSE (M0 review)
reviewed_at: 2026-12-01
```

```yaml
library_name: Protocol Buffers
vendor: Google / protobuf project
version: "protoc build-time tool: 36.2 installed on dev machines (brew); latest observed upstream release at review: v36.2; runtime representation shipped via prost (Rust), not the protobuf C++/C# runtimes"
source_url: https://github.com/protocolbuffers/protobuf
binary_source: build-time only (protoc from CI image / vcpkg; not shipped in okaki binaries)
license_type: "NOASSERTION (observed LICENSE file at e5bed28 is BSD-3-Clause-style redistribution text; GitHub license detection reports NOASSERTION — treat as BSD-3-Clause pending legal review)"
redistributable: true (build tooling; notices accompany source-available builds)
redistribution_terms: "ship license text for any redistributed protoc (M2 build-docs; legal review)"
runtime_dependency: none (build-time tool)
driver_dependency: none
supported_devices: [n/a]
minimum_driver_version: n/a
package_sha256: pending-bundling (M2 packaging + SBOM; build-tool hash recorded in build docs)
export_control_notes: none known
notice_required: true
sbom_component_id: pending-sbom (M2, build-tool class)
reviewer: PSE (M0 review)
reviewed_at: 2026-12-01
```

## Open items for M0 exit review

- **RustCrypto**: no license verification possible at org level; per-crate
  verification is an M1 gate (REF-005/REF-006). Export-control classification
  of crypto primitives required before any redistributable build.
- All `pending-…` values must be filled before the first shipping build; the
  validator/packaging gates reject `pending-` at M2.
