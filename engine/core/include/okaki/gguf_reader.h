// GGUF reader primitives (PR-023a, SEC-006, design §3.2 module `loader`).
//
// A model file is untrusted input. Every count, length and offset read here is
// checked against a pre-declared ceiling *before* anything is allocated, and
// every failure is reported as a status instead of an exception or an
// out-of-bounds read. Format facts come from the public GGUF specification
// recorded in docs/references/gguf-spec.md; this implementation is independent
// (REF-002/REF-003).
//
// Scope of this file: magic/version detection, the alignment primitives, a
// bounded read cursor, overflow-checked header + metadata-KV parsing, and the
// mapping from a parse status onto a registered OKK-* code. The tensor table
// lives in okaki/gguf_tensor_table.h (PR-023b-1); metadata semantic lint
// (key naming, UTF-8 checks) stays out of the engine's bounded parse.
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

namespace okaki::loader {

// --- format constants -------------------------------------------------------

// 'G','G','U','F' read as a little-endian 32-bit integer. GGUF is
// little-endian by default; comparing the assembled integer keeps the byte
// order explicit instead of relying on the host's endianness.
constexpr std::uint32_t kGgufMagic = 0x46554747u;

// The only format version this reader accepts. Version 1 and 2 predate the
// certified model pipeline and no certified model uses them; anything that is
// not exactly this version fails closed (kUnsupportedVersion).
constexpr std::uint32_t kSupportedGgufVersion = 3;

// Alignment used when the file does not declare `general.alignment`. The
// specification requires a declared alignment to be a multiple of 8.
constexpr std::uint64_t kDefaultGgufAlignment = 32;

// magic(4) + version(4) + tensor_count(8) + metadata_kv_count(8).
constexpr std::uint64_t kGgufHeaderBytes = 24;

// Smallest byte cost of one metadata key/value pair: an empty key string
// (8-byte length) + the value type (4 bytes) + the cheapest value (1 byte).
// Used to bound a declared KV count by the bytes that are actually present.
constexpr std::uint64_t kMinMetadataKvBytes = 13;

// Absolute ceilings. They are paired with file-size-derived limits so a huge
// file cannot imply a huge allocation and a small file cannot smuggle in a
// large one (design §12: pre-declared allocation ceilings).
constexpr std::uint64_t kMaxMetadataEntries = 65536;
constexpr std::uint64_t kMaxMetadataValueBytes = 8ull * 1024 * 1024;
// Every factor carries a 64-bit suffix: an `int` product would be implicitly
// widened on assignment, which the clang-tidy gate rejects.
constexpr std::uint64_t kMaxArrayElements = 1024ull * 1024ull;
constexpr std::uint64_t kMaxMetadataValues = 4ull * 1024 * 1024;

// Arrays nest; the depth bound keeps recursion finite and the total stored
// value count finite.
constexpr std::uint64_t kMaxMetadataDepth = 8;

enum class GgufStatus : std::uint8_t {
    kOk = 0,
    kTruncated,           // the input ended in the middle of a field
    kBadMagic,            // not a GGUF file
    kUnsupportedVersion,  // parsed magic, but a version we refuse to parse
    kBadAlignment,        // zero or not a power of two
    kInvalidValueType,    // a value type code outside the specification
    kInvalidBool,         // a boolean byte other than 0 or 1
    kLimitExceeded,       // a declared count/length/depth beyond its ceiling
    kOffsetOverflow,      // aligned offset arithmetic would wrap
    // Tensor-table statuses (see okaki/gguf_tensor_table.h).
    kInvalidTensorName,      // name too long, or containing an embedded NUL
    kDuplicateTensorName,    // two tensors declare the same name
    kInvalidTensorShape,     // too many dimensions, a negative extent, or an overflowing product
    kInvalidTensorType,      // a tensor type code outside the specification
    kUnalignedTensorOffset,  // a tensor offset that is not a multiple of the alignment
    kOffsetOutOfRange,       // a declared offset that points past the end of the input
    // Metadata statuses (see okaki/gguf_metadata.h). Appended last so the codes
    // above keep their numbering.
    kDuplicateMetadataKey,  // two entries declare the same key okaki extracts
};

const char* gguf_status_name(GgufStatus status) noexcept;

// The registered OKK-* code (`schema/errors.yaml`) an operator is shown for a
// parse failure, or `nullptr` for kOk. The registry is append-only, so this
// mapping only ever adds codes.
const char* gguf_status_error_code(GgufStatus status) noexcept;

// --- limits -----------------------------------------------------------------

// Every ceiling a single parse may use. Built from the declared file size, so
// a 4 KiB file can never justify a megabyte-scale allocation.
struct ReadLimits {
    std::uint64_t metadata_entries = 0;  // key/value pairs accepted
    std::uint64_t value_bytes = 0;       // longest string accepted
    std::uint64_t array_elements = 0;    // longest array accepted
    std::uint64_t metadata_values = 0;   // total values retained
    std::uint64_t depth = 0;             // array nesting accepted
};

ReadLimits limits_for_file_size(std::uint64_t file_size) noexcept;

// --- alignment primitives ---------------------------------------------------

// `aligned` is `offset` rounded up to a multiple of `alignment`. Fails with
// kBadAlignment when the alignment is zero or not a power of two, and with
// kOffsetOverflow when rounding would wrap around 2^64.
GgufStatus align_offset(std::uint64_t offset, std::uint64_t alignment,
                        std::uint64_t& aligned) noexcept;

// --- bounded read cursor ----------------------------------------------------

// Reads from one contiguous input buffer and never reads past its end. The
// first failure is sticky: later reads report the same status without moving.
class BoundedCursor {
public:
    explicit BoundedCursor(std::span<const std::uint8_t> data) noexcept
        : data_(data) {}

    GgufStatus status() const noexcept { return status_; }
    bool ok() const noexcept { return status_ == GgufStatus::kOk; }
    std::size_t position() const noexcept { return position_; }
    std::size_t remaining() const noexcept { return data_.size() - position_; }

    // Reads exactly `width` bytes as a little-endian scalar. Supported widths
    // are 1, 2, 4 and 8 bytes, signed or unsigned.
    template <typename T>
    GgufStatus read(T& out) noexcept {
        static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>,
                      "read() accepts integral scalar types only");
        constexpr std::size_t kWidth = sizeof(T);
        static_assert(kWidth == 1 || kWidth == 2 || kWidth == 4 || kWidth == 8,
                      "GGUF scalars are 1, 2, 4 or 8 bytes wide");
        if (!ok()) {
            return status_;
        }
        if (remaining() < kWidth) {
            status_ = GgufStatus::kTruncated;
            return status_;
        }
        std::uint64_t raw = 0;
        for (std::size_t i = 0; i < kWidth; ++i) {
            raw |= static_cast<std::uint64_t>(data_[position_ + i]) << (8 * i);
        }
        position_ += kWidth;
        // C++20 defines the conversion of an out-of-range value to a signed
        // type as two's-complement modulo arithmetic, so negative values
        // survive without implementation-defined behaviour.
        out = static_cast<T>(raw);
        return GgufStatus::kOk;
    }

    // Borrows `length` bytes as a view; allocates nothing.
    GgufStatus read_view(std::uint64_t length, std::string_view& out) noexcept;

    // Advances by `length` bytes, validating the range and the arithmetic.
    GgufStatus skip(std::uint64_t length) noexcept;

private:
    std::span<const std::uint8_t> data_;
    std::size_t position_ = 0;
    GgufStatus status_ = GgufStatus::kOk;
};

// --- metadata values --------------------------------------------------------

// The value-type codes the GGUF specification defines run 0..12, so a byte is
// the smallest type that holds the whole set. The wire type field is still
// read as a 32-bit integer and checked by `is_known_value_type` before any
// enum is formed, so an out-of-range code never lands in this type.
enum class GgufValueType : std::uint8_t {
    kUint8 = 0,
    kInt8 = 1,
    kUint16 = 2,
    kInt16 = 3,
    kUint32 = 4,
    kInt32 = 5,
    kFloat32 = 6,
    kBool = 7,
    kString = 8,
    kArray = 9,
    kUint64 = 10,
    kInt64 = 11,
    kFloat64 = 12,
};

// True for every value type code the specification defines.
constexpr bool is_known_value_type(std::uint32_t raw) noexcept {
    return raw <= static_cast<std::uint32_t>(GgufValueType::kFloat64);
}

// A parsed metadata value. Integers and booleans keep their value in
// `integer`; float32 keeps its bit pattern in the low 32 bits of `integer`
// and float64 in all 64. Strings and array elements borrow the input buffer
// and the store respectively, so nothing is copied per value.
struct GgufValue {
    GgufValueType type = GgufValueType::kUint8;
    std::uint64_t integer = 0;
    std::string_view text;
    std::span<const GgufValue> elements;
    // Only meaningful for `type == kArray`: the element type the file declared
    // for that array. It is recorded even when the array holds no elements,
    // because the declaration is the file's own statement about its contents and
    // a consumer expecting a particular element type must not read a wrongly
    // typed empty array as a valid one.
    GgufValueType element_type = GgufValueType::kUint8;

    float as_float32() const noexcept {
        const std::uint32_t bits = static_cast<std::uint32_t>(integer & 0xFFFF'FFFFull);
        return std::bit_cast<float>(bits);
    }

    double as_float64() const noexcept { return std::bit_cast<double>(integer); }
};

// Stable-address storage for parsed arrays. `std::deque` never moves existing
// elements, so spans handed out here stay valid while the store lives.
//
// The store refuses to grow past `max_values`, which the limits derive from the
// file size: this is what keeps a crafted nesting bomb from allocating without
// bound. The caller owns the store and it must outlive every span taken from
// it.
class GgufValueStore {
public:
    explicit GgufValueStore(std::uint64_t max_values) noexcept : max_values_(max_values) {}

    // Reserves a chunk of exactly `count` default-constructed values and hands
    // back a writable view. `count` must already be bounded by the caller's
    // limits; the store only enforces its own total ceiling.
    GgufStatus reserve_span(std::uint64_t count, std::span<GgufValue>& out);

    std::uint64_t value_count() const noexcept { return value_count_; }

private:
    std::deque<std::vector<GgufValue>> chunks_;
    std::uint64_t max_values_ = 0;
    std::uint64_t value_count_ = 0;
};

struct GgufMetadataEntry {
    std::string_view key;  // borrows the input buffer
    GgufValue value;
};

// Parses one value, starting at its 4-byte type header. `depth` counts array
// nesting and is rejected past `limits.depth`. Array elements carry no header
// of their own: the array's element-type field describes them, so a scalar
// array is `count` contiguous values and a nested array recurses through its
// own element-type and count fields.
GgufStatus parse_metadata_value(BoundedCursor& cursor, const ReadLimits& limits,
                                std::uint64_t depth, GgufValueStore& store,
                                GgufValue& out);

// Parses `declared_entries` key/value pairs. The result borrows both `cursor`'s
// buffer and `store`, which must outlive it.
GgufStatus parse_metadata_block(BoundedCursor& cursor, std::uint64_t declared_entries,
                                const ReadLimits& limits, GgufValueStore& store,
                                std::vector<GgufMetadataEntry>& out);

// --- header -----------------------------------------------------------------

struct GgufHeader {
    std::uint32_t version = 0;
    std::uint64_t tensor_count = 0;
    std::uint64_t metadata_kv_count = 0;
};

// Reads the fixed-size header and rejects anything the reader will not parse.
// The declared KV count is checked against the bytes actually present so a
// corrupt count fails before the metadata loop starts allocating.
GgufStatus parse_gguf_header(BoundedCursor& cursor, const ReadLimits& limits,
                             GgufHeader& out);

}  // namespace okaki::loader