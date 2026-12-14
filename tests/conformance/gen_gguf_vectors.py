#!/usr/bin/env python3
"""Generate the `gguf` conformance-vector corpus (issue #105, PR-023b-2).

Every byte sequence here is built from the public GGUF v3 field layout as
recorded in docs/references/gguf-spec.md and the okaki-side ceilings in
engine/core/include/okaki/gguf_reader.h / gguf_tensor_table.h. No file, code,
or fixture is taken from any upstream implementation (A-5, R-4); the vectors
pin okaki's own fail-closed behaviour on malformed and adversarial input.

Run from anywhere:

    python tests/conformance/gen_gguf_vectors.py

The output file is generated: edit this script, not vectors/gguf.yaml.
"""
from __future__ import annotations

import os
import struct

import yaml

MAGIC = 0x46554747  # "GGUF" little-endian, the v3 magic the reference pins.

# GgufValueType codes (engine/core/include/okaki/gguf_reader.h).
TYPE_U32 = 4
TYPE_BOOL = 7
TYPE_STRING = 8
TYPE_ARRAY = 9
TYPE_U64 = 10

DEFAULT_ALIGNMENT = 32  # kDefaultGgufAlignment


def header(tensors: int = 0, kvs: int = 0, version: int = 3, magic: int = MAGIC) -> bytes:
    return struct.pack("<IIQQ", magic, version, tensors, kvs)


def kv(key: str, type_code: int, payload: bytes) -> bytes:
    kb = key.encode("utf-8")
    return struct.pack("<Q", len(kb)) + kb + struct.pack("<I", type_code) + payload


def str_value(s: str) -> bytes:
    sb = s.encode("utf-8")
    return struct.pack("<Q", len(sb)) + sb


def u64_value(v: int) -> bytes:
    return struct.pack("<Q", v)


def tensor(name: str, dims: list[int], type_code: int, offset: int) -> bytes:
    nb = name.encode("utf-8")
    return (
        struct.pack("<Q", len(nb))
        + nb
        + struct.pack("<I", len(dims))
        + b"".join(struct.pack("<q", d) for d in dims)
        + struct.pack("<i", type_code)
        + struct.pack("<Q", offset)
    )


def pad(data: bytes, alignment: int = DEFAULT_ALIGNMENT) -> bytes:
    remainder = len(data) % alignment
    return data if remainder == 0 else data + b"\x00" * (alignment - remainder)


NOT_GGUF = "OKK-MDL-GGUF-NOT-GGUF"
MALFORMED = "OKK-MDL-GGUF-MALFORMED"
TOO_LARGE = "OKK-MDL-GGUF-TOO-LARGE"


def build_vectors() -> list[dict]:
    vectors: list[dict] = []

    def add(vid: str, description: str, data: bytes, ok: bool, code: str | None = None) -> None:
        entry: dict = {
            "id": vid,
            "description": description,
            "input": {"bytes": data.hex()},
            "expect": {"ok": ok},
        }
        if not ok:
            entry["expect"]["code"] = code
        vectors.append(entry)

    # Positive control: the smallest file the ingest path accepts. The header
    # alone (24 bytes) is not enough — the tensor-data region must start on the
    # 32-byte default alignment, so eight pad bytes make the file valid.
    add(
        "gguf-minimal-valid",
        "Minimal valid file: empty header (0 tensors, 0 KVs) padded to the "
        "32-byte default alignment; the positive control every rejection "
        "vector below is measured against.",
        pad(header()),
        True,
    )

    add(
        "gguf-bad-magic",
        "First four bytes are not the GGUF magic: not a file okaki could "
        "ever load, whatever else it contains.",
        pad(header(magic=0x12345678)),
        False,
        NOT_GGUF,
    )

    add(
        "gguf-unsupported-version",
        "Version 2 instead of the only supported version 3: the file is not "
        "in a format this engine reads.",
        pad(header(version=2)),
        False,
        NOT_GGUF,
    )

    add(
        "gguf-truncated-header",
        "File ends inside the 24-byte header, before the metadata KV count: "
        "a truncated read, not a verdict on the rest of the file.",
        struct.pack("<IIQ", MAGIC, 3, 0),
        False,
        MALFORMED,
    )

    add(
        "gguf-metadata-count-overclaim",
        "Header declares 2 metadata KVs but only 20 bytes follow, below the "
        "13-byte floor of one KV pair: the declared count is refused against "
        "the bytes actually present, before any allocation.",
        header(kvs=2) + b"\x00" * 20,
        False,
        TOO_LARGE,
    )

    add(
        "gguf-metadata-truncated-key",
        "One KV pair declared; its key claims 5 bytes but only 2 are present: "
        "a truncated key read, refused as malformed rather than padded or "
        "guessed.",
        # 24-byte header + 8-byte key length + 2 of 5 key bytes + 3 pad bytes,
        # so the declared 1 KV clears the 13-bytes-per-KV floor check.
        header(kvs=1) + struct.pack("<Q", 5) + b"ab" + b"\x00" * 3,
        False,
        MALFORMED,
    )

    add(
        "gguf-unknown-value-type",
        "A metadata value whose type code (13) is outside the 0..12 range the "
        "format defines: invalid value type, refused at the type header.",
        header(kvs=1) + kv("a", 13, b""),
        False,
        MALFORMED,
    )

    add(
        "gguf-invalid-bool",
        "A boolean metadata value of 0x02: bools are one byte restricted to "
        "0 and 1, so this is malformed rather than reinterpreted.",
        header(kvs=1) + kv("flag", TYPE_BOOL, b"\x02"),
        False,
        MALFORMED,
    )

    add(
        "gguf-string-length-overclaim",
        "A string value whose declared length (1000) exceeds the file size: "
        "beyond a ceiling the reader refuses to allocate for, so it is a "
        "size refusal rather than a truncated read.",
        header(kvs=1) + kv("a", TYPE_STRING, struct.pack("<Q", 1000)),
        False,
        TOO_LARGE,
    )

    add(
        "gguf-array-count-overclaim",
        "An array value declaring 1000 elements in a 44-byte file: the count "
        "is refused against the elements that could physically be present.",
        header(kvs=1) + kv("toks", TYPE_ARRAY, struct.pack("<IQ", 0, 1000)),
        False,
        TOO_LARGE,
    )

    add(
        "gguf-tensor-count-overclaim",
        "Header declares 2 tensors but only one record's minimum (24 bytes) "
        "follows: the table's declared count is bounded by the bytes present.",
        header(tensors=2) + b"\x00" * 24,
        False,
        TOO_LARGE,
    )

    # Tensor type codes upstream has removed or left unassigned under the
    # ceiling (OD-8 option B-removed-only; the list is the one transcribed in
    # docs/references/gguf-spec.md's observation record and
    # engine/core/src/gguf_tensor_table.cpp). One vector per removed code:
    # each must be refused as malformed at tensor-table parse time.
    removed_types = {
        4: "Q4_2",
        5: "Q4_3",
        31: "Q4_0_4_4",
        32: "Q4_0_4_8",
        33: "Q4_0_8_8",
        36: "IQ4_NL_4_4",
        37: "IQ4_NL_4_8",
        38: "IQ4_NL_8_8",
    }
    for code, label in sorted(removed_types.items()):
        add(
            f"gguf-removed-tensor-type-{code:02d}",
            f"One tensor declaring removed/unassigned ggml type {code} "
            f"({label}): under the ceiling but withdrawn, so OD-8 refuses it "
            "as malformed (option B-removed-only).",
            pad(header(tensors=1) + tensor("blk", [4], code, 0)),
            False,
            MALFORMED,
        )

    add(
        "gguf-tensor-type-above-ceiling",
        "One tensor declaring type 44, above the highest code the pinned "
        "reference defines: refused even though the format could in principle "
        "grow.",
        pad(header(tensors=1) + tensor("blk", [4], 44, 0)),
        False,
        MALFORMED,
    )

    add(
        "gguf-tensor-name-at-ceiling",
        "A tensor name of exactly 64 bytes: no room for a NUL terminator in "
        "the reference's fixed-size buffer, so the name is refused.",
        pad(header(tensors=1) + tensor("n" * 64, [4], 0, 0)),
        False,
        MALFORMED,
    )

    add(
        "gguf-tensor-name-embedded-nul",
        "A tensor name containing a NUL byte: the name must survive unchanged "
        "in any NUL-terminated consumer, so embedded NULs are refused.",
        pad(header(tensors=1) + tensor("tok.blk\x00x", [4], 0, 0)),
        False,
        MALFORMED,
    )

    add(
        "gguf-duplicate-tensor-name",
        "Two tensor records named 'blk': a file must not be able to silently "
        "shadow one tensor with another.",
        pad(header(tensors=2) + tensor("blk", [4], 0, 0) + tensor("blk", [4], 0, 0)),
        False,
        MALFORMED,
    )

    add(
        "gguf-unaligned-tensor-offset",
        "A tensor whose data offset (3) is not a multiple of the 32-byte "
        "alignment: offsets are relative to the aligned data region and must "
        "land on it.",
        pad(header(tensors=1) + tensor("blk", [4], 0, 3)),
        False,
        MALFORMED,
    )

    add(
        "gguf-tensor-offset-out-of-range",
        "A tensor whose data offset (4096) reaches past the end of the file: "
        "plausible structure, but the offset addresses bytes that do not "
        "exist, so it is a size refusal.",
        pad(header(tensors=1) + tensor("blk", [4], 0, 4096)),
        False,
        TOO_LARGE,
    )

    add(
        "gguf-alignment-wrong-type",
        "general.alignment present but typed u64 instead of the reference's "
        "u32: a wrong-typed alignment key fails closed rather than falling "
        "back to the default, because silent substitution is the degradation "
        "the fail-closed policy refuses.",
        header(kvs=1) + kv("general.alignment", TYPE_U64, u64_value(32)),
        False,
        MALFORMED,
    )

    add(
        "gguf-alignment-zero",
        "general.alignment declared as 0 with one tensor: an alignment of "
        "zero (or any non-power-of-two) cannot place a tensor-data region.",
        pad(
            header(tensors=1, kvs=1)
            + kv("general.alignment", TYPE_U32, struct.pack("<I", 0))
            + tensor("blk", [4], 0, 0)
        ),
        False,
        MALFORMED,
    )

    add(
        "gguf-duplicate-metadata-key",
        "general.architecture present twice: a key the summary extracts must "
        "have exactly one owner, so the ambiguity is refused rather than "
        "silently preferring one occurrence.",
        header(kvs=2)
        + kv("general.architecture", TYPE_STRING, str_value("llama"))
        + kv("general.architecture", TYPE_STRING, str_value("llama")),
        False,
        MALFORMED,
    )

    add(
        "gguf-optional-keys-present",
        "A small file carrying the optional summary keys (architecture, "
        "tokenizer family, a bool, and a u64 alignment): optional keys "
        "present under their accepted types parse clean, the counterpart of "
        "the minimal file's absent keys — reported, never defaulted.",
        pad(
            header(kvs=4)
            + kv("general.architecture", TYPE_STRING, str_value("llama"))
            + kv("tokenizer.ggml.model", TYPE_STRING, str_value("bpe"))
            + kv("add_generation_prompt", TYPE_BOOL, b"\x01")
            + kv("general.alignment", TYPE_U32, struct.pack("<I", 32))
        ),
        True,
    )

    return vectors


def main() -> None:
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    document = {
        "schema_version": 1,
        "suite": "gguf",
        "provenance": {
            "source": "okaki-generated from the public GGUF v3 layout; "
            "no upstream file, code, or fixture is reused",
            "licence": "MIT",
            "reference_record": "gguf-spec",
        },
        "vectors": build_vectors(),
    }
    body = yaml.safe_dump(
        document,
        sort_keys=False,
        allow_unicode=True,
        width=10**6,
        default_flow_style=False,
    )
    out_path = os.path.join(root, "tests", "conformance", "vectors", "gguf.yaml")
    header_comment = (
        "# Generated by tests/conformance/gen_gguf_vectors.py — do not edit.\n"
        "# Regenerate with: python tests/conformance/gen_gguf_vectors.py\n"
        "# Vectors are specification-derived (docs/references/gguf-spec.md,\n"
        "# schema/ ceilings); see docs/references/conformance-vectors.md (A-5).\n"
    )
    with open(out_path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(header_comment + body)
    print(f"wrote {out_path} ({len(document['vectors'])} vectors)")


if __name__ == "__main__":
    main()