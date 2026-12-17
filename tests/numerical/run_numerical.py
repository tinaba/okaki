#!/usr/bin/env python3
"""Numerical harness driver (RT-OP-007, AC-008; PR-040).

Runs the checked-in reference vectors (tests/numerical/vectors/*.num) through
the compiled ``okaki_numerical_runner`` and maps the capability matrix
(schema/capability/cuda.yaml) operation rows to the runner operations that
prove them.

Behaviour:
  * Without ``--matrix-diff``: runs every vector file and exits non-zero on
    any case failure (regression hook, e.g. ctest or CI).
  * With ``--matrix-diff``: additionally reports, for each matrix operation
    row, whether a harness op covers it. A covered row whose runner op fails
    or never ran makes the harness exit non-zero, so a capability-matrix
    change cannot silently outrun the numerical evidence (RT-OP-007 coverage
    hook). Rows explicitly declared as having no CPU harness coverage yet
    (``MATRIX_OP_COVERAGE`` = ``None``: gemm, sampling, tensor_transform) are
    reported as ``PENDING`` without failing; when such a row disappears from
    the mapping table the self-test fails loudly.

Runner binary resolution order:
  1. ``--runner <path>``
  2. ``OKAKI_NUMERICAL_RUNNER`` environment variable
  3. common build-tree locations under the repo root (Debug/Release).

Exit codes: 0 = pass, 1 = case failure, 2 = harness/setup error.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
VECTORS = HERE / "vectors"
MATRIX = REPO / "schema" / "capability" / "cuda.yaml"

# Capability-matrix operation rows -> runner operations (RunXxx in
# engine/kernels/tests/numerical_runner.cpp). ``None`` means the row has no
# harness coverage yet (pending-measurement, no reference vectors): that is
# reported, and with --matrix-diff it is a loud failure (coverage hook).
MATRIX_OP_COVERAGE = {
    "gemm": None,  # RT-BE-009 vendor baseline; CPU harness vectors not applicable
    "dequantization": ["dequantization"],
    "rmsnorm": ["rmsnorm", "layernorm"],
    "rope": ["rope"],
    "attention": ["attention_single_head"],
    "softmax": ["softmax"],
    "activation": ["activation_silu", "activation_gelu_tanh", "activation_relu"],
    "kv_cache_read": ["kv_cache_roundtrip"],
    "kv_cache_write": ["kv_cache_roundtrip"],
    "logits_processing": ["logits_scale_temperature", "logits_apply_allowed_mask"],
    "sampling": None,  # lands with PR-041 greedy sampling / forward pass
    "tensor_transform": None,
}


def find_runner(explicit: str | None) -> Path:
    if explicit:
        path = Path(explicit)
        if not path.is_file():
            fail(f"runner not found: {path}")
        return path
    env = os.environ.get("OKAKI_NUMERICAL_RUNNER")
    if env:
        path = Path(env)
        if not path.is_file():
            fail(f"OKAKI_NUMERICAL_RUNNER does not point to a file: {path}")
        return path
    candidates = [
        REPO / "build" / "kernels" / "Debug" / "okaki_numerical_runner.exe",
        REPO / "build" / "kernels" / "Release" / "okaki_numerical_runner.exe",
        REPO / "build" / "kernels" / "okaki_numerical_runner",
    ]
    for cand in candidates:
        if cand.is_file():
            return cand
    fail(
        "okaki_numerical_runner not found; build the engine (cmake --build "
        "build --target okaki_numerical_runner) or pass --runner/OKAKI_NUMERICAL_RUNNER"
    )


def fail(message: str) -> None:
    print(f"numerical harness: {message}", file=sys.stderr)
    sys.exit(2)


def run_runner(runner: Path, target: Path) -> int:
    cmd = [str(runner), str(target)]
    print(f"+ {' '.join(cmd)}")
    proc = subprocess.run(cmd, check=False)
    return proc.returncode


def parse_matrix_operations(matrix: Path) -> list[str]:
    """Extracts the ``rows`` operation names from the capability matrix.

    Parses with PyYAML -- the same parser ``scripts/validate_matrix.py``
    uses -- so any valid YAML formatting of the ``rows`` list is honoured.
    A line-scanning parser would silently drop rows whose list marker sits
    on its own line, and a dropped row makes the coverage gate pass while
    that operation has no passing vectors. Missing PyYAML is therefore a
    harness error (exit 2), never a silent skip.
    """
    if not matrix.is_file():
        fail(f"capability matrix not found: {matrix}")
    try:
        import yaml
    except ImportError:
        fail("PyYAML is required to read the capability matrix "
             "(python3 -m pip install pyyaml)")
    try:
        with matrix.open(encoding="utf-8") as fh:
            doc = yaml.safe_load(fh)
    except (OSError, yaml.YAMLError) as exc:
        fail(f"cannot parse {matrix}: {exc}")
    ops: list[str] = []
    rows = doc.get("rows") if isinstance(doc, dict) else None
    if not isinstance(rows, list):
        fail(f"{matrix} has no 'rows' list")
    for row in rows:
        name = row.get("operation") if isinstance(row, dict) else None
        if not isinstance(name, str) or not name.strip():
            fail(f"{matrix} contains a row without an 'operation' name")
        ops.append(name.strip())
    if not ops:
        fail(f"no operation rows found in {matrix}")
    return ops


def matrix_diff(runner: Path, runner_rc: int, runner_log: str) -> int:
    """Reports per-matrix-row harness coverage; non-zero on gaps."""
    print()
    print("=== capability matrix coverage (RT-OP-007) ===")
    matrix_ops = parse_matrix_operations(MATRIX)
    covered_ops = {op for ops in MATRIX_OP_COVERAGE.values() if ops for op in ops}

    # Which runner op names actually ran: derive from the runner's own output.
    ran = set()
    for line in runner_log.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] in ("PASS", "FAIL"):
            ran.add(parts[1])

    gaps: list[str] = []
    pending: list[str] = []
    for op in matrix_ops:
        expected = MATRIX_OP_COVERAGE.get(op, [])
        if expected is None:
            note = "no CPU harness coverage (pending); declared gap"
            pending.append(op)
            status = "PENDING"
        elif any(name in covered_ops for name in expected):
            missing = [name for name in expected if name not in ran]
            if missing and runner_rc == 0:
                note = f"expected runner ops never ran: {', '.join(missing)}"
                gaps.append(op)
                status = "GAP"
            else:
                note = f"covered by {', '.join(expected)}"
                status = "OK"
        else:
            note = f"op not in runner: {', '.join(expected)}"
            gaps.append(op)
            status = "GAP"
        print(f"  [{status}] {op}: {note}")

    if gaps:
        print(
            f"matrix-diff: {len(gaps)} covered operation row(s) lack passing "
            f"harness evidence: {', '.join(gaps)}",
            file=sys.stderr,
        )
        return 1
    print(
        "matrix-diff: every covered operation row has harness evidence"
        + (f" (pending, declared: {', '.join(pending)})" if pending else "")
    )
    return 0


def self_test() -> int:
    """Sanity checks that do not need the compiled runner."""
    ok = True
    if not VECTORS.is_dir():
        print(f"self-test FAIL: vectors directory missing: {VECTORS}", file=sys.stderr)
        ok = False
    else:
        files = sorted(VECTORS.glob("*.num"))
        if not files:
            print("self-test FAIL: no .num vector files", file=sys.stderr)
            ok = False
        for path in files:
            text = path.read_text(encoding="utf-8")
            if not text.endswith("\n"):
                print(f"self-test FAIL: {path.name} missing trailing newline", file=sys.stderr)
                ok = False
            if "\r" in text:
                print(f"self-test FAIL: {path.name} has CR characters", file=sys.stderr)
                ok = False
            cases = [ln for ln in text.splitlines() if ln.startswith("CASE ")]
            print(f"self-test: {path.name}: {len(cases)} case(s)")
    unknown = [
        op
        for op in parse_matrix_operations(MATRIX)
        if op not in MATRIX_OP_COVERAGE
    ]
    if unknown:
        print(
            f"self-test FAIL: matrix operation(s) without coverage mapping: {', '.join(unknown)}",
            file=sys.stderr,
        )
        ok = False
    if ok:
        print("self-test: OK")
    return 0 if ok else 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--runner",
        help="path to okaki_numerical_runner (default: $OKAKI_NUMERICAL_RUNNER or build tree)",
    )
    parser.add_argument(
        "--matrix-diff",
        action="store_true",
        help="also verify every capability-matrix operation row has harness evidence",
    )
    parser.add_argument(
        "--self-test",
        action="store_true",
        help="validate vectors + matrix mapping without running the kernel runner",
    )
    args = parser.parse_args()

    if args.self_test:
        return self_test()

    runner = find_runner(args.runner)
    rc = run_runner(runner, VECTORS)
    if rc != 0:
        return 1 if rc == 1 else 2
    if args.matrix_diff:
        # Re-run with capture to learn which ops actually executed.
        proc = subprocess.run(
            [str(runner), str(VECTORS)], capture_output=True, text=True, check=False
        )
        return matrix_diff(runner, proc.returncode, proc.stdout + proc.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())