#!/usr/bin/env python3
"""Reference-vector generator for the numerical harness (PR-040, RT-OP-007).

The harness in `engine/kernels/tests/numerical_runner.cpp` checks every
portable scalar reference kernel against expected outputs stored under
`vectors/`. This script computes those expected outputs with independent
Python reference formulas (double precision, or exact float32 simulation for
the dequantization and copy-exact ops) and writes the vector files. The
generated files are checked in: CI and local ctest compare the engine's
kernels against the checked-in data, never against a recomputation, so a
kernel regression cannot "move the goalposts" by regenerating vectors.

Determinism: every input comes from a fixed-seed LCG; regenerating on any
platform reproduces byte-identical files (%.9g float formatting, sorted case
order). Re-run only when the reference semantics change, and review the diff
as a numerical-contract change.

Vector format (documented in tests/numerical/README.md):

    CASE <op> <name> tol=<abs-tol>
    KEY <name>=<value> [<name>=<value> ...]
    IN  <name> = <value> [<value> ...]
    BIN <name> = <hex> [<hex> ...]
    OUT <name> = <value> [<value> ...]
"""
from __future__ import annotations

import math
import os
import random
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
VECTORS = os.path.join(HERE, "vectors")


# ---------------------------------------------------------------------------
# deterministic input generation
# ---------------------------------------------------------------------------

def lcg(seed: int) -> random.Random:
    return random.Random(seed)


def floats(rng: random.Random, n: int, lo: float = -1.0, hi: float = 1.0) -> list[float]:
    return [rng.uniform(lo, hi) for _ in range(n)]


def f32(x: float) -> float:
    """Round a double to the nearest float32 (exact, round-to-nearest)."""
    return struct.unpack("<f", struct.pack("<f", x))[0]


def fmt(xs) -> str:
    return " ".join("%.9g" % x for x in xs)


def fmt_f32(xs) -> str:
    # 17-significant-digit formatting for vectors the runner compares with
    # tol=0: strtod recovers the exact double that was rounded to f32, so an
    # f32 kernel result (widened to double) matches bit-for-bit.
    return " ".join("%.17g" % f32(x) for x in xs)


# ---------------------------------------------------------------------------
# reference formulas (independent of engine/kernels/src)
# ---------------------------------------------------------------------------

def ref_rmsnorm(x, w, eps):
    ms = sum(v * v for v in x) / len(x)
    inv = 1.0 / math.sqrt(ms + eps)
    return [x[i] * inv * w[i] for i in range(len(x))]


def ref_layernorm(x, gamma, beta, eps):
    n = len(x)
    mean = sum(x) / n
    var = sum((v - mean) ** 2 for v in x) / n
    inv = 1.0 / math.sqrt(var + eps)
    return [(x[i] - mean) * inv * gamma[i] + beta[i] for i in range(n)]


def ref_softmax(x):
    m = max(x)
    exps = [math.exp(v - m) for v in x]
    s = sum(exps)
    return [e / s for e in exps]


def ref_rope(x, position, theta):
    n = len(x)
    half = n // 2
    out = [0.0] * n
    for i in range(half):
        angle = position / (theta ** (2.0 * i / n))
        c, s = math.cos(angle), math.sin(angle)
        out[i] = x[i] * c - x[i + half] * s
        out[i + half] = x[i + half] * c + x[i] * s
    return out


def ref_silu(x):
    return [v / (1.0 + math.exp(-v)) if v > -700 else 0.0 for v in x]


def ref_gelu_tanh(x):
    c = math.sqrt(2.0 / math.pi)
    return [0.5 * v * (1.0 + math.tanh(c * (v + 0.044715 * v ** 3))) for v in x]


def ref_relu(x):
    return [max(0.0, v) for v in x]


def fp16_to_f32(half: int) -> float:
    sign = -1.0 if half & 0x8000 else 1.0
    exp = (half >> 10) & 0x1F
    mant = half & 0x03FF
    if exp == 0:
        if mant == 0:
            return sign * 0.0
        return sign * (mant / 1024.0) * 2.0 ** -15
    if exp == 0x1F:
        return sign * (math.inf if mant == 0 else math.nan)
    return sign * (1.0 + mant / 1024.0) * 2.0 ** (exp - 15)


def ref_dequant_q4k(block: bytes) -> list[float]:
    """Exact float32 simulation of the Q4_K block layout record (quant.h)."""
    assert len(block) == 144
    d = fp16_to_f32(struct.unpack("<H", block[0:2])[0])
    dmin = fp16_to_f32(struct.unpack("<H", block[2:4])[0])
    scales = block[4:16]
    qs = block[16:144]

    def scale_min(j: int):
        if j < 4:
            return scales[j] & 0x3F, scales[j + 4] & 0x3F
        return ((scales[j + 4] & 0x0F) | (((scales[j - 4] >> 6) & 0x3F) << 4),
                ((scales[j + 4] >> 4) & 0x3F) | ((scales[j] >> 6) << 4))

    out: list[float] = []
    sub = 0
    qs_off = 0
    for _group in range(0, 256, 64):
        s0, m0 = scale_min(sub)
        s1, m1 = scale_min(sub + 1)
        d_lo = f32(d * float(s0))
        m_lo = f32(dmin * float(m0))
        d_hi = f32(d * float(s1))
        m_hi = f32(dmin * float(m1))
        qlo = qs[qs_off:qs_off + 32]
        for l in range(32):
            out.append(f32(f32(d_lo * float(qlo[l] & 0x0F)) - m_lo))
        for l in range(32):
            out.append(f32(f32(d_hi * float(qlo[l] >> 4)) - m_hi))
        qs_off += 32
        sub += 2
    return out


def ref_attention(query, keys_rows, values_rows, head_dim):
    """keys_rows/values_rows: list of num_tokens rows for the target head."""
    scores = [
        sum(query[d] * keys_rows[i][d] for d in range(head_dim))
        / math.sqrt(head_dim)
        for i in range(len(keys_rows))
    ]
    p = ref_softmax(scores)
    return [
        sum(p[i] * values_rows[i][d] for i in range(len(values_rows)))
        for d in range(head_dim)
    ]


# ---------------------------------------------------------------------------
# case emission
# ---------------------------------------------------------------------------

class File:
    def __init__(self, name: str):
        self.name = name
        self.lines: list[str] = [
            "# Generated by tests/numerical/gen_reference_vectors.py — do not edit.",
            "# Expected outputs are independent Python reference formulas.",
        ]

    def case(self, op: str, name: str, tol: str, keys: dict | None = None):
        head = f"CASE {op} {name} tol={tol}"
        if keys:
            head += " " + " ".join(f"{k}={v}" for k, v in keys.items())
        self.lines.append(head)

    def inp(self, name: str, xs):
        self.lines.append(f"IN {name} = {fmt(xs)}")

    def bin(self, name: str, chunks: list[bytes]):
        self.lines.append(f"BIN {name} = " + " ".join(c.hex() for c in chunks))

    def out(self, name: str, xs, exact: bool = False):
        self.lines.append(f"OUT {name} = {fmt_f32(xs) if exact else fmt(xs)}")

    def write(self):
        path = os.path.join(VECTORS, self.name)
        with open(path, "wb") as f:
            f.write(("\n".join(self.lines) + "\n").encode("utf-8"))
        print(f"wrote {os.path.relpath(path, os.path.dirname(HERE))}")


def gen_kernels_i():
    f = File("kernels_i.num")

    rng = lcg(101)
    n = 17
    lhs = floats(rng, n)
    rhs = floats(rng, n)
    f.case("elementwise_add", "add_mixed", "1e-6")
    f.inp("lhs", lhs); f.inp("rhs", rhs)
    f.out("out", [f32(a + b) for a, b in zip(lhs, rhs)])

    f.case("elementwise_mul", "mul_mixed", "1e-6")
    f.inp("lhs", lhs); f.inp("rhs", rhs)
    f.out("out", [f32(a * b) for a, b in zip(lhs, rhs)])

    factor = f32(0.375)
    f.case("elementwise_scale", "scale_half", "1e-6", {"factor": "%.9g" % factor})
    f.inp("x", lhs)
    f.out("out", [f32(v * factor) for v in lhs])

    logits = floats(rng, 13, -5.0, 5.0)
    temp = f32(0.8)
    f.case("logits_scale_temperature", "temperature_08", "1e-6",
           {"temperature": "%.9g" % temp})
    f.inp("logits", logits)
    f.out("out", [f32(v / temp) for v in logits])

    # Masked entries become -inf; the vector's OUT carries only the kept
    # entries, and the runner compares exactly those positions.
    allowed = [1, 0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 1, 1]
    f.case("logits_apply_allowed_mask", "mask_keeps_unmasked", "1e-6")
    f.inp("logits", logits); f.inp("allowed", allowed)
    f.out("out", [logits[i] for i in range(len(logits)) if allowed[i]])

    # dequantization: two deterministic pseudo-random Q4_K blocks
    blocks = []
    for _ in range(2):
        b = bytearray()
        for half in (0x2C00, 0x2800):  # super-block scale/min: 1.0 and 0.5
            b += struct.pack("<H", half)
        b += bytes(rng.randrange(256) for _ in range(12))   # packed scales
        b += bytes(rng.randrange(256) for _ in range(128))  # quant bytes
        blocks.append(bytes(b))
    f.case("dequantization", "q4_k_two_blocks", "0")
    f.bin("block", blocks)
    expected = []
    for blk in blocks:
        expected.extend(ref_dequant_q4k(blk))
    f.out("out", expected)
    f.write()


def gen_kernels_ii():
    f = File("kernels_ii.num")
    rng = lcg(202)

    n = 32
    x = floats(rng, n)
    w = floats(rng, n, 0.5, 1.5)
    eps = 1e-5
    f.case("rmsnorm", "unit_scale", "1e-5", {"eps": "%.9g" % eps})
    f.inp("x", x); f.inp("w", w)
    f.out("out", ref_rmsnorm(x, w, eps))

    gamma = floats(rng, n, 0.5, 1.5)
    beta = floats(rng, n)
    f.case("layernorm", "zero_center", "1e-5", {"eps": "%.9g" % eps})
    f.inp("x", x); f.inp("gamma", gamma); f.inp("beta", beta)
    f.out("out", ref_layernorm(x, gamma, beta, eps))

    row = floats(rng, 11, -8.0, 8.0)
    f.case("softmax", "wide_range", "1e-5")
    f.inp("x", row)
    f.out("out", ref_softmax(row))

    extreme = [1000.0] * 4 + [999.0, 998.5]
    f.case("softmax", "overflow_safe", "1e-5")
    f.inp("x", extreme)
    f.out("out", ref_softmax(extreme))

    head_dim = 8
    rv = floats(rng, head_dim)
    for position in (0, 5, 129):
        f.case("rope", f"position_{position}", "1e-5",
               {"theta": "10000", "position": str(position), "head_dim": str(head_dim)})
        f.inp("x", rv)
        f.out("out", ref_rope(rv, position, 10000.0))

    av = floats(rng, 23)
    f.case("activation_silu", "silu_mixed", "1e-5")
    f.inp("x", av)
    f.out("out", ref_silu(av))

    f.case("activation_gelu_tanh", "gelu_mixed", "1e-5")
    f.inp("x", av)
    f.out("out", ref_gelu_tanh(av))

    f.case("activation_relu", "relu_mixed", "1e-6")
    f.inp("x", av)
    f.out("out", ref_relu(av))
    f.write()


def gen_kernels_iii():
    f = File("kernels_iii.num")
    rng = lcg(303)

    # KV-cache write/read round trip for each slot at a non-trivial position.
    num_heads, max_tokens, head_dim = 2, 6, 4
    for slot in ("keys", "values"):
        src = floats(rng, head_dim)
        f.case("kv_cache_roundtrip", f"roundtrip_{slot}", "0",
               {"num_heads": str(num_heads), "max_tokens": str(max_tokens),
                "head_dim": str(head_dim), "head": "1", "position": "4",
                "slot": slot})
        f.inp("src", src)
        f.out("out", src, exact=True)

    # Attention over cached rows. The runner sentinel-fills rows at and
    # beyond num_tokens, so a kernel that reads past the causal boundary
    # changes the output and fails the case.
    head_dim = 8
    num_heads, max_tokens = 3, 8
    for num_tokens in (1, 5):
        head = 2
        query = floats(rng, head_dim)
        keys = [floats(rng, head_dim) for _ in range(num_tokens)]
        values = [floats(rng, head_dim) for _ in range(num_tokens)]
        f.case("attention_single_head", f"tokens_{num_tokens}", "1e-5",
               {"num_heads": str(num_heads), "max_tokens": str(max_tokens),
                "head_dim": str(head_dim), "head": str(head),
                "num_tokens": str(num_tokens)})
        f.inp("query", query)
        f.inp("keys", [v for row in keys for v in row])
        f.inp("values", [v for row in values for v in row])
        f.out("out", ref_attention(query, keys, values, head_dim))
    f.write()


def main():
    os.makedirs(VECTORS, exist_ok=True)
    gen_kernels_i()
    gen_kernels_ii()
    gen_kernels_iii()


if __name__ == "__main__":
    main()