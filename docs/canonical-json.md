# Okaki Canonical-JSON and Digest Specification

**Status:** normative for plan-digest computation (PR-030); implements the
`canonical-JSON` term of design §6.2 and the determinism expectations behind
RT-ADM-003/RT-ADM-005.
**Reference implementation:** `crates/plan-digest` (Rust, control plane).
Golden vectors are pinned in `crates/plan-digest/tests/golden.rs`.

This document states the canonicalization rules exactly: what bytes a digest
is computed over, which fields enter each digest, and which fields are
deliberately excluded and why. Any change to a rule below is a change to
every stored digest and requires a change-history entry here.

SHA-256 provider note: the engine-side first-party SHA-256 provider (design
§16 OD-9) lives in `okaki_core` and is not linkable from the control plane.
The control plane computes the same SHA-256 algorithm through the RustCrypto
`sha2` crate it already uses for the audit hash chain (`apps/okakid`), so
digest bytes are identical across processes and toolchains.

## 1. Canonical JSON encoding

The canonical form of a JSON value is a sequence of UTF-8 bytes with no byte
order mark and no trailing newline. It is itself valid JSON and re-parses to
the same value; encoding is idempotent.

Rules, applied to every node:

1. **Whitespace.** No insignificant whitespace is emitted: no spaces, tabs,
   or newlines between tokens. Incoming JSON text may contain any JSON
   whitespace; canonicalization discards it, so whitespace differences never
   change a digest.
2. **Object keys.** Keys are sorted by Unicode code point order, which for
   UTF-8 is byte-lexicographic order of the encoded keys. Digest-input keys
   are ASCII `snake_case` (fixed tables below), where this coincides with
   plain ASCII sort. (RFC 8785 sorts by UTF-16 code units; the two orders
   differ only for keys mixing supplementary-plane characters with
   `U+E000..U+FFFF`, which never occurs in okaki digest keys.)
3. **Arrays.** Element order is preserved exactly. Reordering elements is a
   semantic change and must change the digest.
4. **Strings.** Emitted as UTF-8. Escaping is limited to what JSON syntax
   requires: `"` becomes `\"`, `\` becomes `\\`, and code points
   `U+0000..U+001F` become `\b`, `\t`, `\n`, `\f`, `\r`, or `\u00xx` with
   lowercase four-digit hex for the rest. `/` and printable non-ASCII
   characters are never escaped.
5. **Unicode normalization.** None is applied: string values are hashed
   exactly as given, code point for code point. Revisions, UUIDs, and route
   identifiers are identities; normalizing them could conflate distinct
   identities, so byte-exact preservation is the fail-safe choice. Unpaired
   surrogates cannot occur: Rust `str` is well-formed UTF-8, and the parser
   rejects lone-surrogate escapes fail-closed.
6. **Numbers.** Integers are emitted as exact base-10 digits (no leading
   zeros, no `+` sign, no decimal point). Floating-point values are emitted
   as the shortest decimal representation that round-trips to the same
   `f64`, with no exponent notation (Rust `f64` `Display` semantics).
   Consequences, stated exactly:
   - numerically equal values written in different syntactic forms —
     `4`, `4.0`, and `4e0` — canonicalize identically, so number-syntax
     differences never change a digest;
   - `-0.0` is emitted as `-0` and is distinct from `0`;
   - non-finite values (`NaN`, `±Infinity`) are not representable and are
     rejected at parse time (fail-closed); they never reach a digest.

   **Parser guarantee.** Decimal text is parsed with correctly-rounded
   semantics (serde_json `float_roundtrip`): two spellings of the same real
   number — `0.9999999999999999` and `0.99999999999999990` — always produce
   the same `f64` and therefore the same canonical bytes.

   **Integer-literal limits (fail-closed).** `serde_json::Number` stores
   integers as `i64`/`u64` and everything else as `f64`, so an integer
   literal outside those native ranges is rounded at parse time. Text
   canonicalization (`canonical_json_from_str`) therefore accepts integer
   literals only

   - within the native `i64`/`u64` range (emitted as exact digits), or
   - beyond that range, only when the literal already equals the canonical
     fixed-point rendering of the nearest `f64` — its shortest round-trip
     digits, which is exactly what the encoder emits for such values.

   Any other out-of-range literal (for example `18446744073709551617`,
   which would round to the same `f64` as `18446744073709551616`) is
   rejected with an error instead of being silently rounded, so distinct
   integers can never share a digest. The rule keeps the §1 re-parse
   guarantee intact: every canonical number rendering is such a fixed
   point, so canonical bytes always re-parse to themselves. Typed digest
   inputs (§2, §3) use `i64`/`u64` fields and cannot carry out-of-range
   integers at all; the rule binds only the generic text surface.
7. **Literals.** `true`, `false`, and `null` are emitted lowercase.
8. **Duplicate keys.** Canonicalization is defined over parsed values, which
   cannot carry duplicates. The typed digest inputs of §2 and §3 are built
   field by field and cannot contain duplicate keys. If generic canonical
   encoding parses text with duplicate keys, the parser's last-occurrence
   semantics apply; no digest surface relies on that path.

**Digest rendering.** A digest is the SHA-256 of the canonical bytes,
rendered as 64 lowercase hexadecimal characters with no prefix. Every digest
field in okaki (plan digest, hardware snapshot digest, and their wire
surfaces) uses this rendering.

## 2. Hardware snapshot digest

The hardware snapshot digest identifies the *planning-relevant, stable*
facts about the machine a plan was computed for. The canonical document is a
JSON object with exactly these four keys:

| Key | Type | Validation | Why it is in the digest |
|---|---|---|---|
| `compute_capability` | string | non-empty; `major.minor`, e.g. `8.6` | kernel and capability selection is per GPU architecture (design §6.1 measures `cuda_context_fixed` per architecture); a different architecture runs different code |
| `driver_version` | string | non-empty | NVML-reported driver version; a driver change is a revalidation trigger (RT-ADM-004) and changes runtime behavior |
| `gpu_uuid` | string | non-empty | exact physical device identity; two identical GPUs are different plans' subjects |
| `total_memory_bytes` | integer | ≥ 1 | physical VRAM capacity; direct budget-model input (design §6.1 `safety_reserve`) |

`hardware_snapshot_digest` = SHA-256 hex of the canonical JSON of that
object.

**Stabilization rule.** Every included field must be a reproducible function
of the physical device and the installed driver stack: on an unchanged
system, repeated sampling must yield identical values. Fields that are not
reproducible are excluded, fail-closed in both directions — including a
volatile field would make digests churn and RT-ADM-005 apply-time
revalidation would reject plans on unchanged hardware; silently dropping a
*changing but included* field is impossible because the table above is
closed.

**Explicitly excluded fields and why:**

- *Free/used memory, GPU utilization, temperature, power draw, clocks.*
  These fluctuate second to second on an unchanged system. They belong to
  health and metrics surfaces (`/admin/v1/gpu`, engine `Snapshot`), not to
  plan identity.
- *Timestamps* (snapshot time, heartbeat, plan creation time). Same
  churn argument. Plan freshness is carried by plan metadata
  (`created_at`, requirements Appendix A.3), never by the digest.
- *`gpu_model` marketing name.* Diagnostic, not decision-relevant;
  `gpu_uuid` + `compute_capability` + `total_memory_bytes` carry every fact
  the planner uses.
- *Host name, OS build, engine version.* Software-version revalidation is a
  separate apply-time input under RT-ADM-004 and is not part of design §6.2's
  digest field list; hardware identity must not smuggle it in.

## 3. Plan digest

Design §6.2 fixes the digest inputs exactly:

```text
plan_digest = SHA-256(canonical-JSON(model_revision, runtime_profile,
  hardware_snapshot_digest, capability_matrix_revision, kv_format,
  slots, context_limit, micro_batch, backend_route))
```

The canonical document is a JSON object with exactly these nine keys:

| Key | Type | Validation | Source / wire mapping |
|---|---|---|---|
| `model_revision` | string | non-empty | immutable resolved model revision (RT-MOD-001); Appendix A.3 `model_revision` |
| `runtime_profile` | string | one of `EXACT`, `PERFORMANCE`, `CAPACITY`, `BEST_EFFORT`, `MANUAL` (exact case) | Appendix A.3 `runtime_profile`; proto `RuntimeProfile` |
| `hardware_snapshot_digest` | string | 64 lowercase hex chars | §2 of this document |
| `capability_matrix_revision` | string | non-empty | revision of the shipped capability matrix; appears in every plan (design §6.3) |
| `kv_format` | string | non-empty | canonical KV-cache format identifier (RT-ADM-007); the value space is owned by the KV-cache policy, the digest treats it as opaque |
| `slots` | integer | ≥ 1 | Appendix A.3 `slots` |
| `context_limit` | integer | ≥ 1 | Appendix A.3 `context_limit_tokens`; the digest key follows design §6.2's name |
| `micro_batch` | integer | ≥ 1 | design §6.1 budget terms |
| `backend_route` | string | non-empty | selected backend route (Appendix A.3 `backend`); canonical route identifier from the capability matrix |

Validation is fail-closed: an input that violates the table is an error,
never a silently hashed value.

**Revalidation contract** (consumed by PR-031 dry-run and PR-033 apply):
apply-time revalidation recomputes `hardware_snapshot_digest` and
`plan_digest` from the current inputs and rejects on mismatch
(RT-ADM-004/005); any change to a listed input invalidates stored plans
(RT-ADM-007). Because the digests are computed only from the fields listed
above — no timestamps, no volatile telemetry, no environment-derived values
beyond these inputs — the same admission request on unchanged hardware
produces byte-identical digests across runs, processes, and platforms (M4
exit criteria; determinism findings TF-01…TF-05 class concerns).

## 4. Change history

- Initial specification (PR-030, issue #42): rules §1, hardware snapshot
  field table and exclusions §2, plan digest field table §3.
- Review hardening (PR-030 review): correctly-rounded decimal parsing
  (`float_roundtrip`) and the fail-closed integer-literal limit rule of
  §1 rule 6. No pinned golden vector changes: they contain only integers
  within the native range, whose canonical bytes and digests are
  unaffected.