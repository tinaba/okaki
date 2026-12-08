// GGUF tensor-table tests (PR-023b-1, SEC-006): every malformed shape must fail
// closed with a specific status, and every accepted shape must leave the cursor
// exactly on the tensor-data region. Fixtures are hand-built byte sequences; the
// adversarial corpus that enumerates byte-level mutations lands in
// gguf_fuzz_corpus.cpp and is driven by gguf_fuzz_lite_test.cpp (PR-023b-2).
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/gguf_reader.h"
#include "okaki/gguf_tensor_table.h"

using okaki::loader::align_offset;
using okaki::loader::gguf_status_error_code;
using okaki::loader::kMaxGgufTensorNameBytes;
using okaki::loader::kMaxTensorEntries;
using okaki::loader::kMaxGgufTensorType;
using okaki::loader::kMinTensorRecordBytes;
using okaki::loader::kSupportedGgufVersion;
using okaki::loader::limits_for_file_size;
using okaki::loader::parse_gguf_header;
using okaki::loader::parse_tensor_table;
using okaki::loader::tensor_limits_for_file_size;
using okaki::loader::BoundedCursor;
using okaki::loader::GgufHeader;
using okaki::loader::GgufStatus;
using okaki::loader::GgufTensorTable;

namespace {

using bytes = std::vector<std::uint8_t>;

// Minimal hand-built GGUF writer. Nothing here is shared with production code.
class Fixture {
public:
    void u8(std::uint8_t value) { bytes_.push_back(value); }
    void u32(std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    }
    void u64(std::uint64_t value) {
        for (int shift = 0; shift < 64; shift += 8) {
            bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    }
    void string(std::string_view value) {
        u64(value.size());
        for (const char c : value) {
            bytes_.push_back(static_cast<std::uint8_t>(c));
        }
    }

    // One tensor record. Extents are 8 bytes wide on the wire, so a negative
    // extent has to be passed as its two's-complement pattern.
    void tensor(std::string_view name, std::initializer_list<std::uint64_t> dims,
                std::uint32_t type, std::uint64_t offset) {
        string(name);
        u32(static_cast<std::uint32_t>(dims.size()));
        for (const std::uint64_t dim : dims) {
            u64(dim);
        }
        u32(type);
        u64(offset);
    }

    // Pads the absolute buffer up to the next multiple of `alignment`, which is
    // what the parser recomputes as the start of the tensor-data region.
    void pad_to(std::uint64_t alignment) {
        while (bytes_.size() % alignment != 0) {
            bytes_.push_back(0);
        }
    }

    // Drops trailing bytes to build a truncated fixture.
    void truncate(std::size_t keep) { bytes_.resize(keep); }

    const bytes& buffer() const { return bytes_; }
    std::size_t size() const { return bytes_.size(); }

private:
    bytes bytes_;
};

void write_header(Fixture& f, std::uint64_t tensors, std::uint64_t kvs) {
    f.u32(okaki::loader::kGgufMagic);
    f.u32(kSupportedGgufVersion);
    f.u64(tensors);
    f.u64(kvs);
}

struct ParseResult {
    GgufStatus status = GgufStatus::kOk;
    GgufHeader header;
    GgufTensorTable table;
    std::size_t cursor_position = 0;
};

// Parses a whole fixture the way a loader would: limits derived from the
// fixture's own size, header first, then the tensor table.
ParseResult parse_all(const bytes& input, std::uint64_t alignment) {
    ParseResult result;
    const auto limits = limits_for_file_size(input.size());
    const auto tensor_limits = tensor_limits_for_file_size(input.size());
    BoundedCursor cursor{input};
    result.status = parse_gguf_header(cursor, limits, result.header);
    if (result.status != GgufStatus::kOk) {
        return result;
    }
    result.status = parse_tensor_table(cursor, result.header.tensor_count, tensor_limits,
                                       alignment, result.table);
    result.cursor_position = cursor.position();
    return result;
}

// A two-tensor fixture with 32-byte alignment and 64 KiB of tensor data.
// `blk.0.weight` sits at region offset 0 and `output.weight` right after 8 KiB.
//
// The buffer is returned rather than parsed here: parsed names and array spans
// borrow the input, so the buffer has to outlive the parse in the caller.
bytes valid_two_tensor_fixture() {
    Fixture f;
    write_header(f, /*tensors=*/2, /*kvs=*/0);
    f.tensor("blk.0.weight", {4096, 4096}, /*type=*/1, /*offset=*/0);
    f.tensor("output.weight", {1024, 4096}, /*type=*/1, /*offset=*/8192);
    f.pad_to(32);
    // 64-bit factors: an `int` product compared against std::size_t would be
    // an implicit widening (bugprone-implicit-widening-of-multiplication-result).
    for (std::size_t i = 0; i < 64ull * 1024ull; ++i) {
        f.u8(static_cast<std::uint8_t>(i & 0xFFu));
    }
    return f.buffer();
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }
    // --- limits derived from the file size ---------------------------------
    {
        const auto tiny = tensor_limits_for_file_size(kMinTensorRecordBytes * 3);
        assert(tiny.tensors == 3);
        assert(tensor_limits_for_file_size(0).tensors == 0);
        assert(tensor_limits_for_file_size(kMaxTensorEntries * kMinTensorRecordBytes * 2u)
                   .tensors == kMaxTensorEntries);
    }

    // --- accepted shapes ---------------------------------------------------
    {
        const bytes input = valid_two_tensor_fixture();
        const ParseResult result = parse_all(input, 32);
        assert(result.status == GgufStatus::kOk);
        assert(result.table.tensors.size() == 2);

        const auto& first = result.table.tensors[0];
        assert(first.name == "blk.0.weight");
        assert(first.dimension_count == 2);
        assert(first.dimensions[0] == 4096);
        assert(first.dimensions[1] == 4096);
        // Unused dimension slots stay zero so a caller cannot read a stale
        // extent out of a shorter shape.
        assert(first.dimensions[2] == 0);
        assert(first.element_count == 4096ull * 4096ull);
        assert(first.type == 1);
        assert(first.data_offset == 0);
        assert(first.file_offset == result.table.tensor_data_offset);

        const auto& second = result.table.tensors[1];
        assert(second.name == "output.weight");
        assert(second.element_count == 1024ull * 4096ull);
        assert(second.data_offset == 8192);
        assert(second.file_offset == result.table.tensor_data_offset + 8192);

        // 24-byte header + 52 + 53 record bytes ends at 129, so the data region
        // is that padded up to the next 32-byte boundary, and the cursor sits on
        // it. Pinning the number also pins the record layout the parser assumes.
        assert(result.table.tensor_data_offset == 160);
        assert(result.table.tensor_data_offset == result.cursor_position);
    }

    // --- zero tensors: the table is still aligned --------------------------
    {
        Fixture f;
        write_header(f, /*tensors=*/0, /*kvs=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kOk);
        assert(result.table.tensors.empty());
        assert(result.table.tensor_data_offset == 32);
        assert(result.cursor_position == 32);
    }

    // --- a larger alignment moves the data region --------------------------
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor("tok.weight", {1, 1}, /*type=*/1, /*offset=*/0);
        f.pad_to(128);
        const ParseResult aligned = parse_all(f.buffer(), 128);
        assert(aligned.status == GgufStatus::kOk);
        assert(aligned.table.tensor_data_offset % 128 == 0);
        assert(aligned.table.tensor_data_offset > 24);
    }

    // --- declared counts ---------------------------------------------------
    {
        // More tensors than the file size can justify.
        Fixture f;
        write_header(f, /*tensors=*/1000, /*kvs=*/0);
        f.tensor("blk.0.weight", {1}, /*type=*/1, /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kLimitExceeded);
    }
    {
        // The count fits the file size but not the bytes left after the header.
        Fixture f;
        write_header(f, /*tensors=*/4, /*kvs=*/0);
        for (std::size_t i = f.size(); i < 100; ++i) {
            f.u8(0);
        }
        assert(f.size() == 100);
        const ParseResult result = parse_all(f.buffer(), 32);
        // limits.tensors == 100 / 24 == 4, but only 76 bytes remain: 76 / 24 == 3.
        assert(result.status == GgufStatus::kLimitExceeded);
    }

    // --- tensor names ------------------------------------------------------
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor(std::string(kMaxGgufTensorNameBytes, 'a'), {1}, /*type=*/1, /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kInvalidTensorName);
    }
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        // An embedded NUL must survive into the fixture: a plain literal passed
        // to string_view would stop at it.
        f.tensor(std::string_view("blk\0.weight", 11), {1}, /*type=*/1, /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kInvalidTensorName);
    }
    {
        Fixture f;
        write_header(f, /*tensors=*/2, /*kvs=*/0);
        f.tensor("dup.weight", {1}, /*type=*/1, /*offset=*/0);
        f.tensor("dup.weight", {2}, /*type=*/1, /*offset=*/32);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kDuplicateTensorName);
    }

    // --- shapes ------------------------------------------------------------
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor("too.many.dims", {1, 1, 1, 1, 1}, /*type=*/1, /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kInvalidTensorShape);
    }
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        // -1 as a two's-complement 64-bit extent.
        f.tensor("negative.extent", {static_cast<std::uint64_t>(-1)}, /*type=*/1,
                 /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kInvalidTensorShape);
    }
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        // 2^31 x 2^32 exceeds what a signed element count can hold.
        f.tensor("overflow.product", {static_cast<std::uint64_t>(1) << 31, 1ull << 32},
                 /*type=*/1, /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kInvalidTensorShape);
    }
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor("scalar", {}, /*type=*/1, /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kOk);
        assert(result.table.tensors[0].dimension_count == 0);
        assert(result.table.tensors[0].element_count == 1);
    }

    // --- tensor types ------------------------------------------------------
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor("unknown.type", {1}, kMaxGgufTensorType + 1, /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kInvalidTensorType);
    }
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor("top.type", {1}, kMaxGgufTensorType, /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kOk);
    }
    // Codes the reference has withdrawn or never assigned stay below the ceiling,
    // so the ceiling alone would accept them (OD-8). Each has to fail closed on
    // its own: a table that accepted one would hand a quantisation the backend
    // cannot dequantise.
    for (const std::uint32_t removed : {4u, 5u, 31u, 32u, 33u, 36u, 37u, 38u}) {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor("removed.type", {64, 64}, removed, /*offset=*/0);
        f.pad_to(32);
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kInvalidTensorType);
        // OD-8 wants the withdrawn codes to surface through the same registered
        // code as an unassigned one, so operators get one remediation path.
        const char* code = gguf_status_error_code(result.status);
        assert(code != nullptr && std::string_view(code) == "OKK-MDL-GGUF-MALFORMED");
    }

    // --- truncation --------------------------------------------------------
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor("truncated.record", {1}, /*type=*/1, /*offset=*/0);
        f.truncate(f.size() - 4);  // drop the offset field
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kTruncated);
    }

    // --- alignment ---------------------------------------------------------
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor("unaligned.offset", {1}, /*type=*/1, /*offset=*/1);
        f.pad_to(32);
        for (std::size_t i = 0; i < 64; ++i) {
            f.u8(0);
        }
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kUnalignedTensorOffset);
    }
    {
        Fixture f;
        write_header(f, /*tensors=*/1, /*kvs=*/0);
        f.tensor("past.end", {1}, /*type=*/1, /*offset=*/1ull << 40);
        f.pad_to(32);
        for (std::size_t i = 0; i < 64; ++i) {
            f.u8(0);
        }
        const ParseResult result = parse_all(f.buffer(), 32);
        assert(result.status == GgufStatus::kOffsetOutOfRange);
    }
    {
        // The declared alignment is not a power of two.
        Fixture f;
        write_header(f, /*tensors=*/0, /*kvs=*/0);
        f.pad_to(8);
        const ParseResult result = parse_all(f.buffer(), 24);
        assert(result.status == GgufStatus::kBadAlignment);
        std::uint64_t aligned = 0;
        assert(align_offset(0, 0, aligned) == GgufStatus::kBadAlignment);
    }

    // --- the status-to-code mapping is total -------------------------------
    {
        assert(gguf_status_error_code(GgufStatus::kOk) == nullptr);
        assert(std::string_view(gguf_status_error_code(GgufStatus::kBadMagic)) ==
               "OKK-MDL-GGUF-NOT-GGUF");
        assert(std::string_view(gguf_status_error_code(GgufStatus::kUnsupportedVersion)) ==
               "OKK-MDL-GGUF-NOT-GGUF");
        assert(std::string_view(gguf_status_error_code(GgufStatus::kLimitExceeded)) ==
               "OKK-MDL-GGUF-TOO-LARGE");
        assert(std::string_view(gguf_status_error_code(GgufStatus::kOffsetOutOfRange)) ==
               "OKK-MDL-GGUF-TOO-LARGE");
        assert(std::string_view(gguf_status_error_code(GgufStatus::kTruncated)) ==
               "OKK-MDL-GGUF-MALFORMED");
        assert(std::string_view(gguf_status_error_code(GgufStatus::kDuplicateTensorName)) ==
               "OKK-MDL-GGUF-MALFORMED");
        assert(std::string_view(gguf_status_error_code(GgufStatus::kUnalignedTensorOffset)) ==
               "OKK-MDL-GGUF-MALFORMED");

        // Every value but kOk maps to a registered code, so no failure can reach
        // an operator without one. kOk is the only success and has no code.
        for (int value = 1; value <= 255; ++value) {
            const auto status = static_cast<GgufStatus>(value);
            assert(status != GgufStatus::kOk);
            assert(gguf_status_error_code(status) != nullptr);
        }
    }

    return 0;
}