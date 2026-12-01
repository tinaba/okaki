#!/usr/bin/env python3
"""Schema validator for shipped data files (PR-008).

Validates, without inventing values:
  - schema/compatibility.yaml   (RT-COMP-001..005)
  - schema/capability/*.yaml    (RT-OP-001..005)

Core rules:
  - Every entry/row must carry every field its schema requires (RT-COMP-001,
    RT-OP-002), enums must be respected.
  - A row/entry marked `certified` must not contain `pending-*` values: a
    certified label may only rest on measured evidence (RT-COMP-002 fail
    closed; REL-001).
  - The CUDA capability matrix must cover every operation class named by
    RT-OP-003 (rmsnorm/layernorm accepted as alternatives).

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
    if errors:
        for err in errors:
            print(f"error: {err}")
        print(f"FAIL: {len(errors)} error(s)", file=sys.stderr)
        return 1
    print(f"ok: {compat_count} compatibility entries, "
          f"{row_count} capability rows across {len(cap_files)} matrix file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
