#!/usr/bin/env python3
"""Schema validator for shipped data files (PR-008).

Validates, without inventing values:
  - schema/compatibility.yaml        (RT-COMP-001..005)
  - schema/capability/*.yaml        (RT-OP-001..005)
  - schema/templates/*.yaml         (chat-template subset spec + support matrix,
                                     design §7.3 / TF-02)

Core rules:
  - Every entry/row must carry every field its schema requires (RT-COMP-001,
    RT-OP-002), enums must be respected.
  - A row/entry marked `certified` must not contain `pending-*` values: a
    certified label may only rest on measured evidence (RT-COMP-002 fail
    closed; REL-001).
  - The CUDA capability matrix must cover every operation class named by
    RT-OP-003 (rmsnorm/layernorm accepted as alternatives).
  - A template-subset spec must state a version, list the constructs it
    supports **and** the ones it rejects, and must never enable lossy
    approximation (TF-02: a subset that degrades silently is a defect).

Exit code 0 = all matrices valid; 1 = validation errors.
"""
from __future__ import annotations

import glob
import os
import re
import sys

try:
    import yaml
except ImportError:  # pragma: no cover
    print("error: pyyaml is required (pip install pyyaml)", file=sys.stderr)
    sys.exit(2)

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

PENDING_RE = re.compile(r"^pending", re.IGNORECASE)

COMPAT_STATUSES = {"certified", "candidate", "uncertified"}
COMPAT_REQUIRED = [
    "id", "status", "gpu_model", "compute_capability", "operating_system",
    "driver_min", "driver_max", "cuda_runtime", "cublaslt", "nvml",
    "engine_version_min", "engine_version_max", "certification_run",
]
CC_RE = re.compile(r"^\d+\.\d+$")

CAP_REQUIRED_TOP = ["schema_version", "backend", "matrix_revision",
                    "runtime_profiles", "rows"]
ROW_REQUIRED = [
    "operation", "provider", "data_types", "quant_formats",
    "gpu_architectures", "workspace_limit", "cpu_fallback_policy",
    "runtime_profile_behavior", "numerical_tolerance",
    "performance_certification_status", "diagnostic_route",
]
CPU_FALLBACK = {"deny", "experimental_only"}
PERF_STATUSES = {"certified", "uncertified", "denied"}

# RT-OP-003 coverage: every group must have at least one matching operation.
REQUIRED_OPS = [
    ("gemm", {"gemm"}),
    ("dequantization", {"dequantization"}),
    ("rmsnorm or layernorm", {"rmsnorm", "layernorm"}),
    ("rope", {"rope"}),
    ("attention", {"attention"}),
    ("softmax", {"softmax"}),
    ("activation", {"activation"}),
    ("kv-cache read", {"kv_cache_read"}),
    ("kv-cache write", {"kv_cache_write"}),
    ("logits processing", {"logits_processing"}),
    ("sampling", {"sampling"}),
    ("tensor transforms", {"tensor_transform", "tensor_transforms"}),
]


TEMPLATE_STATUSES = {"specification", "implemented"}
TEMPLATE_TOP_REQUIRED = ["schema_version", "subset_version", "status",
                         "fail_closed", "supported", "unsupported", "limits"]
TEMPLATE_CATEGORIES = ("statements", "expressions", "filters", "context_variables")
TEMPLATE_FAIL_CLOSED_REQUIRED = [
    "lossy_approximation_allowed", "on_unsupported_construct",
    "on_unknown_filter", "on_unknown_context_variable", "on_missing_mapping_key",
    "on_type_mismatch", "on_limit_exceeded", "error_codes",
]
TEMPLATE_LIMITS_REQUIRED = ["max_depth", "max_statements", "max_nodes", "max_output_bytes"]
SEMVER_RE = re.compile(r"^\d+\.\d+\.\d+$")
TPL_CODE_RE = re.compile(r"^OKK-TPL-[A-Z][A-Z0-9-]*$")

# Template support matrix (schema/templates/support-matrix.yaml, PR-026c):
# family rows gate registration by GGUF `general.architecture`. A family is
# only `supported` when its published templates were sampled against the
# subset spec and the samples are recorded — an empty `supported` row is
# invented coverage, which TF-02 forbids (TF-02, design §7.3).
MATRIX_TOP_REQUIRED = ["schema_version", "matrix_revision", "subset_version",
                       "fail_closed", "families"]
MATRIX_ROW_REQUIRED = ["id", "status", "note", "sampled_templates"]
MATRIX_ROW_STATUSES = {"supported", "awaiting-corpus"}
MATRIX_FAIL_CLOSED_REQUIRED = [
    "lossy_approximation_allowed", "on_matrix_invalid", "on_family_unlisted",
    "on_family_not_supported", "on_unsupported_construct", "error_codes",
]
MATRIX_FAIL_CLOSED_CODES_REQUIRED = [
    "family_unlisted", "family_not_supported", "unsupported_construct",
    "limit_exceeded", "malformed_template",
]
# The engine maps each rejection reason to exactly this registered code
# (engine/core/src/template_gate.cpp); a data edit must not be able to
# redirect a rejection reason to a differently-meaning code.
MATRIX_EXPECTED_CODES = {
    "family_unlisted": "OKK-TPL-FAMILY-UNSUPPORTED",
    "family_not_supported": "OKK-TPL-FAMILY-UNSUPPORTED",
    "unsupported_construct": "OKK-TPL-UNSUPPORTED",
    "limit_exceeded": "OKK-TPL-LIMIT",
    "malformed_template": "OKK-TPL-MALFORMED",
}

# Required fields per construct category, split by whether the construct is
# supported (PR-026b renders it) or unsupported (PR-026c rejects it). An
# unsupported construct still needs a reason, so the spec explains the gap
# instead of silently dropping the construct from both lists.
TPL_FIELDS = {
    "supported": {
        "statements": ["id", "syntax", "semantics"],
        "expressions": ["id", "syntax", "semantics"],
        "filters": ["id", "signature", "semantics", "rejection"],
        "context_variables": ["id", "type", "semantics"],
    },
    "unsupported": {
        "statements": ["id", "syntax", "reason"],
        "expressions": ["id", "syntax", "reason"],
        "filters": ["id", "syntax", "reason"],
        "context_variables": ["id", "type", "reason"],
    },
}


def is_pending(value: object) -> bool:
    if isinstance(value, str):
        return bool(PENDING_RE.match(value.strip()))
    if isinstance(value, dict):
        return any(is_pending(v) for v in value.values())
    if isinstance(value, list):
        return any(is_pending(v) for v in value)
    return False


def load(path: str, errors: list[str]) -> object | None:
    try:
        with open(path, encoding="utf-8") as fh:
            return yaml.safe_load(fh)
    except (OSError, yaml.YAMLError) as exc:
        errors.append(f"{path}: cannot load: {exc}")
        return None


def check_certified_clean(label: str, obj: object, errors: list[str]) -> None:
    if is_pending(obj):
        errors.append(
            f"{label}: marked certified but contains pending-* values; "
            f"certification requires measured REL evidence (REL-001)")


def validate_compat(path: str, errors: list[str]) -> int:
    data = load(path, errors)
    if not isinstance(data, dict):
        errors.append(f"{path}: top level must be a mapping")
        return 1
    if "schema_version" not in data:
        errors.append(f"{path}: missing schema_version")
    entries = data.get("entries")
    if not isinstance(entries, list):
        errors.append(f"{path}: entries must be a list")
        return 1
    seen: set[str] = set()
    for i, entry in enumerate(entries):
        label = f"{path}: entries[{i}]"
        if not isinstance(entry, dict):
            errors.append(f"{label}: must be a mapping")
            continue
        for field in COMPAT_REQUIRED:
            if field not in entry:
                errors.append(f"{label}: missing required field '{field}'")
        eid = entry.get("id")
        if eid in seen:
            errors.append(f"{label}: duplicate id '{eid}'")
        seen.add(eid)
        status = entry.get("status")
        if status not in COMPAT_STATUSES:
            errors.append(f"{label}: status '{status}' not in {sorted(COMPAT_STATUSES)}")
        cc = entry.get("compute_capability", "")
        if not isinstance(cc, str) or not CC_RE.match(cc):
            errors.append(f"{label}: compute_capability must be '<major>.<minor>'")
        if status == "certified":
            check_certified_clean(label, entry, errors)
    return len(entries)


def validate_capability(path: str, errors: list[str]) -> int:
    data = load(path, errors)
    if not isinstance(data, dict):
        errors.append(f"{path}: top level must be a mapping")
        return 1
    for field in CAP_REQUIRED_TOP:
        if field not in data:
            errors.append(f"{path}: missing {field}")
    profiles = data.get("runtime_profiles") or []
    rows = data.get("rows") or []
    if not isinstance(rows, list):
        errors.append(f"{path}: rows must be a list")
        return 1
    seen: set[str] = set()
    for i, row in enumerate(rows):
        label = f"{path}: rows[{i}]"
        if not isinstance(row, dict):
            errors.append(f"{label}: must be a mapping")
            continue
        for field in ROW_REQUIRED:
            if field not in row:
                errors.append(f"{label}: missing required field '{field}'")
        op = row.get("operation")
        if op in seen:
            errors.append(f"{label}: duplicate operation '{op}'")
        seen.add(op)
        if row.get("cpu_fallback_policy") not in CPU_FALLBACK:
            errors.append(f"{label}: cpu_fallback_policy must be in {sorted(CPU_FALLBACK)}")
        perf = row.get("performance_certification_status")
        if perf not in PERF_STATUSES:
            errors.append(
                f"{label}: performance_certification_status must be in {sorted(PERF_STATUSES)}")
        behavior = row.get("runtime_profile_behavior")
        if isinstance(behavior, dict):
            missing = set(profiles) - set(behavior)
            extra = set(behavior) - set(profiles)
            if missing:
                errors.append(f"{label}: runtime_profile_behavior missing {sorted(missing)}")
            if extra:
                errors.append(f"{label}: runtime_profile_behavior unknown profiles {sorted(extra)}")
        elif behavior is not None:
            errors.append(f"{label}: runtime_profile_behavior must be a mapping")
        if perf == "certified":
            check_certified_clean(label, row, errors)
    # RT-OP-003 coverage (CUDA backend only for now)
    if data.get("backend") == "cuda":
        for name, aliases in REQUIRED_OPS:
            if not seen & aliases:
                errors.append(f"{path}: RT-OP-003 coverage missing: {name}")
    return len(rows)


def validate_template_spec(path: str, errors: list[str]) -> int:
    """Validate a chat-template subset specification (design §7.3, TF-02)."""
    data = load(path, errors)
    if not isinstance(data, dict):
        errors.append(f"{path}: top level must be a mapping")
        return 0
    for field in TEMPLATE_TOP_REQUIRED:
        if field not in data:
            errors.append(f"{path}: missing {field}")

    version = data.get("subset_version", "")
    if not isinstance(version, str) or not SEMVER_RE.match(version):
        errors.append(f"{path}: subset_version must be '<major>.<minor>.<patch>'")
    status = data.get("status")
    if status not in TEMPLATE_STATUSES:
        errors.append(f"{path}: status '{status}' not in {sorted(TEMPLATE_STATUSES)}")

    # Fail-closed invariant: the spec may never authorize a lossy approximation.
    policy = data.get("fail_closed")
    if not isinstance(policy, dict):
        errors.append(f"{path}: fail_closed must be a mapping")
    else:
        for field in TEMPLATE_FAIL_CLOSED_REQUIRED:
            if field not in policy:
                errors.append(f"{path}: fail_closed missing required field '{field}'")
        if policy.get("lossy_approximation_allowed") is not False:
            errors.append(
                f"{path}: fail_closed.lossy_approximation_allowed must be false; a subset that "
                f"approximates silently is the TF-02 defect this specification prevents")
        # Every fail-closed reason names the code an operator sees, so no
        # rejection path can ship without one (and none can share a code with a
        # silently different meaning).
        codes = policy.get("error_codes")
        if not isinstance(codes, dict) or not codes:
            errors.append(f"{path}: fail_closed.error_codes must be a non-empty mapping")
        else:
            for reason, code in codes.items():
                if not isinstance(code, str) or not TPL_CODE_RE.match(code):
                    errors.append(
                        f"{path}: fail_closed.error_codes.{reason} must be an OKK-TPL-* code literal")

    seen: dict[str, set[str]] = {}
    count = 0
    for side in ("supported", "unsupported"):
        section = data.get(side)
        if not isinstance(section, dict):
            errors.append(f"{path}: {side} must be a mapping")
            continue
        for category in TEMPLATE_CATEGORIES:
            label = f"{path}: {side}.{category}"
            items = section.get(category)
            if not isinstance(items, list):
                errors.append(f"{label} must be a list")
                continue
            if not items:
                errors.append(
                    f"{label} is empty; the spec must state explicitly which {category[:-1]} "
                    f"are rejected (TF-02 requires the unsupported list, not just the supported one)")
                continue
            ids = seen.setdefault(side, set())
            for i, item in enumerate(items):
                item_label = f"{label}[{i}]"
                if not isinstance(item, dict):
                    errors.append(f"{item_label}: must be a mapping")
                    continue
                for field in TPL_FIELDS[side][category]:
                    if not item.get(field):
                        errors.append(f"{item_label}: missing required field '{field}'")
                cid = item.get("id")
                if not isinstance(cid, str):
                    errors.append(f"{item_label}: id must be a string")
                    continue
                if cid in ids:
                    errors.append(f"{item_label}: duplicate id '{cid}' in {side}")
                ids.add(cid)
                count += 1
    for category in TEMPLATE_CATEGORIES:
        overlap = seen.get("supported", set()) & seen.get("unsupported", set())
        for cid in sorted(overlap):
            errors.append(
                f"{path}: {category} id '{cid}' is listed as both supported and unsupported")

    whitespace = data.get("supported", {}).get("whitespace_control") \
        if isinstance(data.get("supported"), dict) else None
    if whitespace is not None:
        if not isinstance(whitespace, dict) or not isinstance(whitespace.get("enabled"), bool):
            errors.append(f"{path}: supported.whitespace_control.enabled must be a boolean")
        elif not (whitespace.get("rule") or "").strip():
            errors.append(f"{path}: supported.whitespace_control.rule must not be empty")

    limits = data.get("limits")
    if not isinstance(limits, dict):
        errors.append(f"{path}: limits must be a mapping")
    else:
        for field in TEMPLATE_LIMITS_REQUIRED:
            value = limits.get(field)
            if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                errors.append(f"{path}: limits.{field} must be a positive integer")
        if "provisional" not in limits:
            errors.append(
                f"{path}: limits.provisional must state whether the ceilings are measured or "
                f"provisional (unmeasured values may not imply certification evidence)")
    return count


def validate_template_matrix(path: str, spec_versions: dict[str, str],
                             errors: list[str]) -> int:
    """Validate the template support matrix (design §7.3, PR-026c)."""
    data = load(path, errors)
    if not isinstance(data, dict):
        errors.append(f"{path}: top level must be a mapping")
        return 0
    for field in MATRIX_TOP_REQUIRED:
        if field not in data:
            errors.append(f"{path}: missing {field}")

    subset_version = data.get("subset_version", "")
    if not isinstance(subset_version, str) or not SEMVER_RE.match(subset_version):
        errors.append(f"{path}: subset_version must be '<major>.<minor>.<patch>'")
    elif spec_versions and subset_version not in spec_versions.values():
        errors.append(
            f"{path}: subset_version '{subset_version}' does not match the subset spec "
            f"version(s) {sorted(spec_versions.values())}")

    policy = data.get("fail_closed")
    if not isinstance(policy, dict):
        errors.append(f"{path}: fail_closed must be a mapping")
    else:
        for field in MATRIX_FAIL_CLOSED_REQUIRED:
            if field not in policy:
                errors.append(f"{path}: fail_closed missing required field '{field}'")
        if policy.get("lossy_approximation_allowed") is not False:
            errors.append(
                f"{path}: fail_closed.lossy_approximation_allowed must be false (TF-02)")
        for field in MATRIX_FAIL_CLOSED_REQUIRED:
            if field in ("error_codes", "lossy_approximation_allowed"):
                continue
            # A blank or missing value must fail too: only the literal passes.
            if policy.get(field) != "reject_registration":
                errors.append(
                    f"{path}: fail_closed.{field} must be 'reject_registration'; "
                    f"the matrix gate never admits a family by fallback")
        codes = policy.get("error_codes")
        if not isinstance(codes, dict):
            errors.append(f"{path}: fail_closed.error_codes must be a mapping")
        else:
            for reason in MATRIX_FAIL_CLOSED_CODES_REQUIRED:
                code = codes.get(reason)
                expected = MATRIX_EXPECTED_CODES[reason]
                if code != expected:
                    errors.append(
                        f"{path}: fail_closed.error_codes.{reason} must be '{expected}' "
                        f"(the engine's registered mapping); got {code!r}")
            for reason in codes:
                if reason not in MATRIX_FAIL_CLOSED_CODES_REQUIRED:
                    errors.append(f"{path}: fail_closed.error_codes unknown reason '{reason}'")

    families = data.get("families")
    if not isinstance(families, list):
        errors.append(f"{path}: families must be a list")
        return 0
    if not families:
        errors.append(f"{path}: families is empty; a gate with no rows rejects everything "
                      f"by absence and hides which families were meant to be sampled")
    seen: set[str] = set()
    for i, row in enumerate(families):
        label = f"{path}: families[{i}]"
        if not isinstance(row, dict):
            errors.append(f"{label}: must be a mapping")
            continue
        for field in MATRIX_ROW_REQUIRED:
            if field not in row:
                errors.append(f"{label}: missing required field '{field}'")
        fid = row.get("id")
        if not isinstance(fid, str) or not fid.strip():
            errors.append(f"{label}: id must be a non-empty string")
        elif fid in seen:
            errors.append(f"{label}: duplicate family id '{fid}'")
        seen.add(fid)
        status = row.get("status")
        if status not in MATRIX_ROW_STATUSES:
            errors.append(f"{label}: status '{status}' not in {sorted(MATRIX_ROW_STATUSES)}")
        note = row.get("note")
        if not isinstance(note, str) or not note.strip():
            errors.append(f"{label}: note must be a non-empty string")
        samples = row.get("sampled_templates")
        if not isinstance(samples, list):
            errors.append(f"{label}: sampled_templates must be a list")
        elif any(not isinstance(s, str) or not s.strip() for s in samples):
            errors.append(f"{label}: sampled_templates entries must be non-empty strings")
        elif status == "supported" and not samples:
            errors.append(
                f"{label}: status 'supported' with no sampled_templates is invented "
                f"coverage; record the sampled templates or keep the row 'awaiting-corpus'")
    return len(families)


def main(argv: list[str]) -> int:
    errors: list[str] = []
    compat_path = os.path.join(REPO, "schema", "compatibility.yaml")
    compat_count = validate_compat(compat_path, errors) if os.path.exists(compat_path) else 0
    cap_files = sorted(glob.glob(os.path.join(REPO, "schema", "capability", "*.yaml")))
    if not cap_files:
        errors.append("schema/capability/*.yaml: no matrix files found")
    row_count = 0
    for path in cap_files:
        row_count += validate_capability(path, errors)
    tpl_files = sorted(glob.glob(os.path.join(REPO, "schema", "templates", "*.yaml")))
    if not tpl_files:
        errors.append("schema/templates/*.yaml: no chat-template subset specification found")
    # Classify template files: a support matrix carries `families`, a subset
    # spec carries `subset_version`. Specs are validated first so matrices can
    # be checked against the spec version they claim to implement.
    spec_paths: list[str] = []
    spec_versions: dict[str, str] = {}
    matrix_paths: list[str] = []
    for path in tpl_files:
        data = load(path, errors)
        if not isinstance(data, dict):
            errors.append(f"{path}: top level must be a mapping")
            continue
        if "families" in data:
            matrix_paths.append(path)
        elif "subset_version" in data:
            spec_paths.append(path)
            spec_versions[path] = str(data.get("subset_version", ""))
        else:
            errors.append(
                f"{path}: not a subset spec (no 'subset_version') and not a support "
                f"matrix (no 'families')")
    if matrix_paths and not spec_paths:
        errors.append("schema/templates/*.yaml: support matrix present but no Jinja subset "
                      "spec; a matrix's subset_version must match a spec it is checked against")
    tpl_count = 0
    for path in spec_paths:
        tpl_count += validate_template_spec(path, errors)
    matrix_count = 0
    for path in matrix_paths:
        matrix_count += validate_template_matrix(path, spec_versions, errors)
    if errors:
        for err in errors:
            print(f"error: {err}")
        print(f"FAIL: {len(errors)} error(s)", file=sys.stderr)
        return 1
    print(f"ok: {compat_count} compatibility entries, "
          f"{row_count} capability rows across {len(cap_files)} matrix file(s), "
          f"{tpl_count} template constructs across {len(spec_paths)} subset spec(s), "
          f"{matrix_count} support-matrix family rows across {len(matrix_paths)} matrix file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
