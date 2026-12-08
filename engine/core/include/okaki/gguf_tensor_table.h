// GGUF tensor-table parsing (PR-023b-1, SEC-006, design §3.2 module `loader`,
// §8 step 4 VERIFY lint as scoped by §16 OD-7).
//
// The tensor table sits between the metadata block and the tensor data. It is
// untrusted input like every other part of a model file: the declared tensor
// count, every name, every dimension and every data offset is checked against a
// pre-declared ceiling before anything is retained, and the alignment padding
// that separates the table from the tensor data is recomputed here rather than
// trusted. Nothing is ever read past the end of the input buffer.
//
// Field widths follow the reference implementation recorded in
// docs/references/gguf-spec.md (ggml `src/gguf.cpp`, GGUF v3), where a tensor
// record is
//
//   name        u64 length, then that many bytes
//   n_dims      u32
//   dimensions  n_dims values of 8 bytes each (signed on the wire)
//   type        i32, the ggml tensor type code
//   offset      u64, relative to the start of the tensor-data region
//
// The reader and the writer in that reference agree on these widths, and the
// format description in the same repository states them the same way.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "okaki/gguf_reader.h"

namespace okaki::loader {

// Name-buffer bound. A name whose length reaches this is rejected, matching
// the reference implementation, which cannot store it with a terminator.
constexpr std::uint64_t kMaxGgufTensorNameBytes = 64;

// Most dimensions a tensor may declare.
constexpr std::uint32_t kMaxGgufTensorDimensions = 4;

// Ceiling on the tensor type code, tracking the highest code the reference
// defines at the revision docs/references/gguf-spec.md is pinned to. This is a
// ceiling, not a membership test: a code within the ceiling that upstream has
// since left unassigned is still refused, per OD-8 in docs/design.md §16. The
// removed-code list lives in that reference's observation record, not here,
// because the reference — not this constant — is the review gate.
constexpr std::uint32_t kMaxGgufTensorType = 43;

// Absolute ceiling on the number of tensor records in one file.
constexpr std::uint64_t kMaxTensorEntries = 65536;

// Smallest byte cost of one record that declares no dimensions: name length
// (8) + dimension count (4) + type (4) + offset (8). Used to bound a declared
// tensor count by the bytes that are actually present.
constexpr std::uint64_t kMinTensorRecordBytes = 24;

// The ceilings a single tensor-table parse may use. Built from the declared
// file size so a small file can never justify a large allocation.
struct TensorTableLimits {
    std::uint64_t tensors = 0;  // tensor records accepted
};

TensorTableLimits tensor_limits_for_file_size(std::uint64_t file_size) noexcept;

struct GgufTensorInfo {
    std::string_view name;  // borrows the input buffer
    std::uint32_t dimension_count = 0;
    // Filled from index 0 up to `dimension_count`; the remaining slots stay 0.
    std::uint64_t dimensions[kMaxGgufTensorDimensions] = {0, 0, 0, 0};
    // Product of the dimensions, so a caller never recomputes it. A tensor
    // without dimensions has an element count of 1, matching ggml.
    std::uint64_t element_count = 1;
    std::uint32_t type = 0;          // ggml tensor type code
    std::uint64_t data_offset = 0;   // relative to the tensor-data region
    std::uint64_t file_offset = 0;   // absolute: tensor-data region + data_offset
};

struct GgufTensorTable {
    std::vector<GgufTensorInfo> tensors;
    // Absolute position where tensor data begins: the end of the table, padded
    // up to the declared alignment. Tensor offsets are relative to this point.
    std::uint64_t tensor_data_offset = 0;
};

// Parses `declared_tensors` records starting at the cursor.
//
// `alignment` is the alignment the model declares (`general.alignment`); it is
// a parameter rather than something read here so that metadata-key extraction
// keeps one owner. A zero or non-power-of-two alignment fails with
// kBadAlignment.
//
// On success the cursor is left exactly at `tensor_data_offset`, so the caller
// can read tensor data without recomputing the padding.
//
// Only the offsets themselves are checked. Whether each tensor's byte length
// fits before the end of the input needs the per-type block size and is done
// where tensor data is loaded, not here.
GgufStatus parse_tensor_table(BoundedCursor& cursor, std::uint64_t declared_tensors,
                              const TensorTableLimits& limits, std::uint64_t alignment,
                              GgufTensorTable& out);

}  // namespace okaki::loader