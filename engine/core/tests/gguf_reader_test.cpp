// GGUF reader primitive tests (PR-023a, SEC-006): every malformed shape must
// fail closed with a specific status, and no fixture may be large enough for a
// ceiling check to matter. Fixtures are hand-built byte sequences; the
// adversarial corpus lands with PR-023b.
#include <array>
#include <bit>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/gguf_reader.h"

using okaki::loader::align_offset;
using okaki::loader::limits_for_file_size;
using okaki::loader::parse_gguf_header;
using okaki::loader::parse_metadata_block;
using okaki::loader::GgufHeader;
using okaki::loader::GgufMetadataEntry;
using okaki::loader::GgufStatus;
using okaki::loader::GgufValue;
using okaki::loader::GgufValueStore;
using okaki::loader::GgufValueType;
using okaki::loader::BoundedCursor;
using okaki::loader::kMaxArrayElements;
using okaki::loader::kMaxMetadataEntries;
using okaki::loader::kSupportedGgufVersion;

namespace {

using bytes = std::vector<std::uint8_t>;

// Minimal hand-built GGUF writer. Nothing here is shared with production code.
class Fixture {
public:
    void u8(std::uint8_t value) { bytes_.push_back(value); }
    void u16(std::uint16_t value) {
        for (int shift = 0; shift < 16; shift += 8) {
            bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    }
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
    void key_value(std::string_view key, std::uint32_t type) {
        string(key);
        u32(type);
    }
    // Array body: element type plus the element count. The array's own value
    // type header belongs to the caller, and elements carry no header.
    void array(std::uint32_t element_type, std::uint64_t count) {
        u32(element_type);
        u64(count);
    }

    const bytes& buffer() const { return bytes_; }
    std::size_t size() const { return bytes_.size(); }

private:
    bytes bytes_;
};

// Writes magic, version and both counts. The caller appends the body.
void write_header(Fixture& f, std::uint32_t version, std::uint64_t tensors,
                  std::uint64_t kvs) {
    f.u32(okaki::loader::kGgufMagic);
    f.u32(version);
    f.u64(tensors);
    f.u64(kvs);
}

struct ParseResult {
    GgufStatus status = GgufStatus::kOk;
    GgufHeader header;
    std::vector<GgufMetadataEntry> entries;
    GgufValueStore store = GgufValueStore(0);
};

// Parses a whole fixture the way a loader would: limits derived from the
// fixture's own size, header first, then the metadata block.
ParseResult parse_all(const bytes& input) {
    ParseResult result;
    const auto limits = limits_for_file_size(input.size());
    result.store = GgufValueStore(limits.metadata_values);
    BoundedCursor cursor{input};
    result.status = parse_gguf_header(cursor, limits, result.header);
    if (result.status != GgufStatus::kOk) {
        return result;
    }
    result.status = parse_metadata_block(cursor, result.header.metadata_kv_count, limits,
                                         result.store, result.entries);
    return result;
}

// Appends `depth` levels of nesting around a uint32 leaf: `depth - 1` arrays
// whose single element is another array, then the array that holds the leaf.
void append_nested_arrays(Fixture& f, std::uint64_t depth, std::uint32_t leaf) {
    assert(depth >= 1);
    for (std::uint64_t level = 0; level + 1 < depth; ++level) {
        f.array(static_cast<std::uint32_t>(GgufValueType::kArray), 1);
    }
    f.array(static_cast<std::uint32_t>(GgufValueType::kUint32), 1);
    f.u32(leaf);
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }
    // --- limits derived from the file size ---------------------------------
    {
        const auto tiny = limits_for_file_size(26);
        assert(tiny.metadata_entries == 2);   // 26 / 13
        assert(tiny.value_bytes == 26);
        assert(tiny.array_elements == 26);
        assert(tiny.metadata_values == 26);

        const auto huge = limits_for_file_size(1ull << 40);
        assert(huge.metadata_entries == kMaxMetadataEntries);
        assert(huge.array_elements == kMaxArrayElements);
        assert(huge.value_bytes == okaki::loader::kMaxMetadataValueBytes);
    }

    // --- alignment primitives ----------------------------------------------
    {
        std::uint64_t aligned = 0;
        assert(align_offset(0, 32, aligned) == GgufStatus::kOk && aligned == 0);
        assert(align_offset(32, 32, aligned) == GgufStatus::kOk && aligned == 32);
        assert(align_offset(33, 32, aligned) == GgufStatus::kOk && aligned == 64);
        // Not a power of two, and zero: both fail closed.
        assert(align_offset(0, 24, aligned) == GgufStatus::kBadAlignment);
        assert(align_offset(0, 0, aligned) == GgufStatus::kBadAlignment);
        // Rounding 2^64-8 up to a multiple of 32 would wrap past 2^64.
        assert(align_offset((1ull << 63) * 2 - 8, 32, aligned) == GgufStatus::kOffsetOverflow);
    }

    // --- bounded cursor -----------------------------------------------------
    {
        const std::uint8_t raw[] = {0x01, 0x02, 0x03, 0x04, 0x05};
        BoundedCursor cursor{raw};
        assert(cursor.remaining() == std::size(raw));
        std::uint32_t wide = 0;
        assert(cursor.read(wide) == GgufStatus::kOk);
        // Little-endian assembly, independent of the host byte order.
        assert(wide == 0x04030201u);
        assert(cursor.position() == 4);
        // One byte left: a 4-byte read must fail and stay failed.
        assert(cursor.read(wide) == GgufStatus::kTruncated);
        assert(!cursor.ok());
        assert(cursor.status() == GgufStatus::kTruncated);
        assert(cursor.position() == 4);  // a failed read never advances
        assert(cursor.skip(1) == GgufStatus::kTruncated);
    }

    // --- nominal header and metadata ---------------------------------------
    {
        Fixture f;
        write_header(f, kSupportedGgufVersion, 0, 1);
        f.key_value("general.alignment", static_cast<std::uint32_t>(GgufValueType::kUint32));
        f.u32(32);

        auto result = parse_all(f.buffer());
        assert(result.status == GgufStatus::kOk);
        assert(result.header.version == kSupportedGgufVersion);
        assert(result.header.tensor_count == 0);
        assert(result.header.metadata_kv_count == 1);
        assert(result.entries.size() == 1);
        assert(result.entries[0].key == "general.alignment");
        assert(result.entries[0].value.type == GgufValueType::kUint32);
        assert(result.entries[0].value.integer == 32);
    }

    // --- magic and version --------------------------------------------------
    {
        Fixture not_gguf;
        not_gguf.u32(0x46465547u);  // "GUFF": right size, wrong signature
        not_gguf.u32(kSupportedGgufVersion);
        not_gguf.u64(0);
        not_gguf.u64(0);
        auto bad_magic = parse_all(not_gguf.buffer());
        assert(bad_magic.status == GgufStatus::kBadMagic);

        // Versions 1 and 2 predate the certified pipeline; a future version is
        // not ours to guess at. Both fail closed.
        for (const std::uint32_t version : {0u, 1u, 2u, 4u}) {
            Fixture f;
            write_header(f, version, 0, 0);
            assert(parse_all(f.buffer()).status == GgufStatus::kUnsupportedVersion);
        }

        // A truncated header is truncation, not a version verdict.
        Fixture short_header;
        write_header(short_header, kSupportedGgufVersion, 0, 0);
        bytes trimmed(short_header.buffer().begin(), short_header.buffer().begin() + 12);
        assert(parse_all(trimmed).status == GgufStatus::kTruncated);
    }

    // --- declared counts above the bytes present ---------------------------
    {
        // Within the file-size ceiling but more pairs than the bytes can hold.
        Fixture f;
        write_header(f, kSupportedGgufVersion, 0, kMaxMetadataEntries);
        assert(parse_all(f.buffer()).status == GgufStatus::kLimitExceeded);

        // A 1000-byte file allows 76 pairs; declaring all 76 with an empty body
        // still exceeds the 75 pairs those bytes could hold.
        Fixture dense;
        write_header(dense, kSupportedGgufVersion, 0, 76);
        while (dense.size() < 1000) {
            dense.u8(0);
        }
        assert(limits_for_file_size(dense.size()).metadata_entries == 76);
        assert(parse_all(dense.buffer()).status == GgufStatus::kLimitExceeded);
    }

    // --- truncated metadata -------------------------------------------------
    {
        Fixture f;
        write_header(f, kSupportedGgufVersion, 0, 1);
        f.key_value("general.name", static_cast<std::uint32_t>(GgufValueType::kString));
        f.u64(16);  // claims 16 bytes, provides none
        assert(parse_all(f.buffer()).status == GgufStatus::kTruncated);
    }

    // --- value types and payloads ------------------------------------------
    {
        Fixture f;
        write_header(f, kSupportedGgufVersion, 0, 7);
        f.key_value("a.u8", static_cast<std::uint32_t>(GgufValueType::kUint8));
        f.u8(0xFE);
        f.key_value("b.i8", static_cast<std::uint32_t>(GgufValueType::kInt8));
        f.u8(0xFF);  // -1, sign-extended into the 64-bit payload
        f.key_value("c.i16", static_cast<std::uint32_t>(GgufValueType::kInt16));
        f.u16(0x8000u);  // -32768
        f.key_value("d.i32", static_cast<std::uint32_t>(GgufValueType::kInt32));
        f.u32(0xFFFF'FF80u);  // -128
        f.key_value("e.f32", static_cast<std::uint32_t>(GgufValueType::kFloat32));
        f.u32(std::bit_cast<std::uint32_t>(1.5f));
        f.key_value("f.f64", static_cast<std::uint32_t>(GgufValueType::kFloat64));
        f.u64(std::bit_cast<std::uint64_t>(-0.25));
        f.key_value("g.bool", static_cast<std::uint32_t>(GgufValueType::kBool));
        f.u8(1);

        auto result = parse_all(f.buffer());
        assert(result.status == GgufStatus::kOk);
        assert(result.entries.size() == 7);
        assert(result.entries[0].value.integer == 0xFE);
        // Every signed width must sign-extend across the whole 64-bit payload.
        // Comparing only the low bits would let a zero-extending widening pass.
        assert(result.entries[1].value.integer == 0xFFFF'FFFF'FFFF'FFFFull);
        assert(result.entries[2].value.integer == 0xFFFF'FFFF'FFFF'8000ull);
        assert(result.entries[3].value.integer == 0xFFFF'FFFF'FFFF'FF80ull);
        assert(static_cast<std::int64_t>(result.entries[1].value.integer) == -1);
        assert(static_cast<std::int64_t>(result.entries[2].value.integer) == -32768);
        assert(static_cast<std::int64_t>(result.entries[3].value.integer) == -128);
        assert(result.entries[4].value.as_float32() == 1.5f);
        assert(result.entries[5].value.as_float64() == -0.25);
        assert(result.entries[6].value.integer == 1);

        // Only 0 and 1 are booleans.
        Fixture bad_bool;
        write_header(bad_bool, kSupportedGgufVersion, 0, 1);
        bad_bool.key_value("h.bool", static_cast<std::uint32_t>(GgufValueType::kBool));
        bad_bool.u8(2);
        assert(parse_all(bad_bool.buffer()).status == GgufStatus::kInvalidBool);

        // Type code 13 is outside the specification.
        Fixture unknown_type;
        write_header(unknown_type, kSupportedGgufVersion, 0, 1);
        unknown_type.key_value("i.unknown", 13);
        unknown_type.u8(0);
        assert(parse_all(unknown_type.buffer()).status == GgufStatus::kInvalidValueType);
    }

    // --- strings and arrays -------------------------------------------------
    {
        Fixture f;
        write_header(f, kSupportedGgufVersion, 0, 4);
        f.key_value("general.name", static_cast<std::uint32_t>(GgufValueType::kString));
        f.string("okaki-test");
        f.key_value("tokens.ids", static_cast<std::uint32_t>(GgufValueType::kArray));
        f.array(static_cast<std::uint32_t>(GgufValueType::kUint32), 3);
        f.u32(1);
        f.u32(2);
        f.u32(3);
        // One nested array: an outer array whose single element is an array.
        f.key_value("matrix", static_cast<std::uint32_t>(GgufValueType::kArray));
        f.array(static_cast<std::uint32_t>(GgufValueType::kArray), 1);
        f.array(static_cast<std::uint32_t>(GgufValueType::kUint16), 2);
        f.u16(0x0011);
        f.u16(0x1234);
        // An array of strings: every element is length-prefixed.
        f.key_value("chat_templates", static_cast<std::uint32_t>(GgufValueType::kArray));
        f.array(static_cast<std::uint32_t>(GgufValueType::kString), 2);
        f.string("chatcmpl");
        f.string("alpaca");

        auto result = parse_all(f.buffer());
        assert(result.status == GgufStatus::kOk);
        assert(result.entries[0].value.text == "okaki-test");
        const auto& ids = result.entries[1].value.elements;
        assert(ids.size() == 3);
        assert(ids[0].integer == 1 && ids[2].integer == 3);
        const auto& outer = result.entries[2].value.elements;
        assert(outer.size() == 1);
        const auto& inner = outer[0].elements;
        assert(inner.size() == 2);
        assert(inner[0].integer == 0x0011 && inner[1].integer == 0x1234);
        const auto& templates = result.entries[3].value.elements;
        assert(templates.size() == 2);
        assert(templates[0].text == "chatcmpl");
        assert(templates[1].text == "alpaca");
    }

    // --- declared lengths beyond their ceiling -----------------------------
    {
        // A string claiming 2^40 bytes in a 60-byte file.
        Fixture f;
        write_header(f, kSupportedGgufVersion, 0, 1);
        f.key_value("general.name", static_cast<std::uint32_t>(GgufValueType::kString));
        f.u64(1ull << 40);
        assert(parse_all(f.buffer()).status == GgufStatus::kLimitExceeded);

        // An array claiming more elements than the file could describe.
        Fixture array_f;
        write_header(array_f, kSupportedGgufVersion, 0, 1);
        array_f.key_value("tokens.ids", static_cast<std::uint32_t>(GgufValueType::kArray));
        array_f.array(static_cast<std::uint32_t>(GgufValueType::kUint8), 1ull << 32);
        assert(parse_all(array_f.buffer()).status == GgufStatus::kLimitExceeded);

        // An array element type outside the specification.
        Fixture bad_element;
        write_header(bad_element, kSupportedGgufVersion, 0, 1);
        bad_element.key_value("tokens.ids", static_cast<std::uint32_t>(GgufValueType::kArray));
        bad_element.array(99, 1);
        assert(parse_all(bad_element.buffer()).status == GgufStatus::kInvalidValueType);
    }

    // --- nesting depth ------------------------------------------------------
    {
        // Eight levels of nesting are inside the declared ceiling.
        Fixture within;
        write_header(within, kSupportedGgufVersion, 0, 1);
        within.key_value("deep", static_cast<std::uint32_t>(GgufValueType::kArray));
        append_nested_arrays(within, okaki::loader::kMaxMetadataDepth, 7);
        auto ok = parse_all(within.buffer());
        assert(ok.status == GgufStatus::kOk);

        // One level past the ceiling fails closed instead of recursing.
        Fixture beyond;
        write_header(beyond, kSupportedGgufVersion, 0, 1);
        beyond.key_value("deep", static_cast<std::uint32_t>(GgufValueType::kArray));
        append_nested_arrays(beyond, okaki::loader::kMaxMetadataDepth + 1, 7);
        assert(parse_all(beyond.buffer()).status == GgufStatus::kLimitExceeded);
    }

    // --- status names are diagnostic strings, never codes ------------------
    {
        assert(std::string(okaki::loader::gguf_status_name(GgufStatus::kBadMagic)) == "bad magic");
        assert(std::string(okaki::loader::gguf_status_name(GgufStatus::kOk)) == "ok");
    }
    return 0;
}