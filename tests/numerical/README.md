# Numerical harness (RT-OP-007, AC-008)

Reference-vector harness for the project kernel implementations in
`engine/kernels/`. Every expected output is computed by an independent Python
reference formula in `gen_reference_vectors.py` — never by the kernel under
test — so the vectors are a genuine oracle for the C++ code.

| File | Role |
|---|---|
| `gen_reference_vectors.py` | Generates the checked-in vector files (deterministic; no timestamps, sorted cases, fixed RNG seeds). |
| `vectors/*.num` | The reference vectors. Checked in; regenerate only via the generator. |
| `run_numerical.py` | Driver: runs the compiled runner, `--matrix-diff` coverage hook, `--self-test`. |
| `engine/kernels/tests/numerical_runner.cpp` | The C++ runner: parses vectors, invokes kernels, compares with per-case tolerance. |

## Regenerating vectors

```
python tests/numerical/gen_reference_vectors.py
```

The generator is deterministic: running it twice on the same platform yields
byte-identical files. Vector files use LF endings and `%.9g` formatting
(except `tol=0` exact-movement vectors, which use `%.17g` of the f32-rounded
value so `strtod` recovers the bit-identical double).

## Vector file format

```
# comment lines start with '#'
CASE <op> <name> tol=<abs-tolerance> [key=value ...]
KEY is folded into the CASE header as space-separated k=v tokens
IN <name> = <float or hex tokens>      # inputs (BIN for byte blocks)
BIN <name> = <hex-byte-groups>         # e.g. Q4_K quantized blocks
OUT <name> = <float tokens>            # expected outputs
```

- One `CASE` until the next `CASE` or EOF; `IN`/`BIN`/`OUT` sections may
  appear in any order inside a case.
- `tol` is an absolute tolerance: `|actual - expected| <= tol`, evaluated in
  double after widening the f32 kernel result.
- The mask case (`logits_apply_allowed_mask`) lists only the kept entries in
  `OUT`; the runner also fail-closed verifies masked entries are `-inf`.
- Runner exit codes: `0` all pass, `1` case failure, `2` hard error (bad
  vector file, unknown op, missing input).

## Covered operations

| Matrix op (`schema/capability/cuda.yaml`) | Runner op(s) |
|---|---|
| dequantization | `dequantization` (Q4_K, exact) |
| rmsnorm | `rmsnorm`, `layernorm` |
| rope | `rope` (KEY: theta, position, head_dim) |
| attention | `attention_single_head` |
| softmax | `softmax` |
| activation | `activation_silu`, `activation_gelu_tanh`, `activation_relu` |
| kv_cache_read / kv_cache_write | `kv_cache_roundtrip` (exact, tol=0) |
| logits_processing | `logits_scale_temperature`, `logits_apply_allowed_mask` |
| gemm, sampling, tensor_transform | pending — declared gaps in `run_numerical.py` |

## Running

```
# via ctest (already wired in engine/kernels/CMakeLists.txt)
ctest --test-dir build -C Debug -R numerical_vectors

# direct
build/kernels/Debug/okaki_numerical_runner.exe tests/numerical/vectors

# driver with capability-matrix coverage hook
python tests/numerical/run_numerical.py --matrix-diff
python tests/numerical/run_numerical.py --self-test
```

`run_numerical.py --matrix-diff` fails if a *covered* matrix operation row
lacks passing evidence or its runner op never ran; rows declared pending
(gemm, sampling, tensor_transform) are reported but do not fail until they
gain (or lose) coverage — the mapping table itself is checked by
`--self-test`.

## Tolerance policy

Tolerances mirror the numerical contract of each kernel and are intentionally
tight: exact data-movement kernels (kv cache round-trip, Q4_K dequantization)
use `tol=0` with `%.17g` expected values; norm/softmax/rope/activation kernels
use `1e-5`–`1e-6` against the f32-rounded Python reference. Loosening a
tolerance is a quality-bar change and requires human approval (see the PR's
Decision record conventions).