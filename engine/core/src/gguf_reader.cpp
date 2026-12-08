// GGUF reader primitives — see include/okaki/gguf_reader.h for the contract.
#include "okaki/gguf_reader.h"

#include <algorithm>
#include <type_traits>
#include <utility>

namespace okaki::loader {

const char* gguf_status_name(GgufStatus status) noexcept {
    switch (status) {
        case GgufStatus::kOk:
            return "ok";
        case GgufStatus::kTruncated:
            return "truncated";
        case GgufStatus::kBadMagic:
            return "bad magic";
        case GgufStatus::kUnsupportedVersion:
            return "unsupported version";
        case GgufStatus::kBadAlignment:
            return "bad alignment";
        case GgufStatus::kInvalidValueType:
            return "invalid value type";
        case GgufStatus::kInvalidBool:
            return "invalid boolean";
        case GgufStatus::kLimitExceeded:
            return "limit exceeded";
        case GgufStatus::kOffsetOverflow:
            return "offset overflow";
        case GgufStatus::kInvalidTensorName:
            return "invalid tensor name";
        case GgufStatus::kDuplicateTensorName:
            return "duplicate tensor name";
        case GgufStatus::kInvalidTensorShape:
            return "invalid tensor shape";
        case GgufStatus::kInvalidTensorType:
            return "invalid tensor type";
        case GgufStatus::kUnalignedTensorOffset:
            return "unaligned tensor offset";
        case GgufStatus::kOffsetOutOfRange:
            return "offset out of range";
        case GgufStatus::kDuplicateMetadataKey:
            return "duplicate metadata key";
    }
    return "unknown status";
}

const char* gguf_status_error_code(GgufStatus status) noexcept {
    switch (status) {
        case GgufStatus::kOk:
            return nullptr;
        case GgufStatus::kBadMagic:
        case GgufStatus::kUnsupportedVersion:
            // The file is not something okaki could ever load, whatever its
            // size or provenance.
            return "OKK-MDL-GGUF-NOT-GGUF";
        case GgufStatus::kLimitExceeded:
        case GgufStatus::kOffsetOverflow:
        case GgufStatus::kOffsetOutOfRange:
            // Structurally plausible, but beyond a ceiling okaki refuses to
            // allocate or address for.
            return "OKK-MDL-GGUF-TOO-LARGE";
        case GgufStatus::kTruncated:
        case GgufStatus::kBadAlignment:
        case GgufStatus::kInvalidValueType:
        case GgufStatus::kInvalidBool:
        case GgufStatus::kInvalidTensorName:
        case GgufStatus::kDuplicateTensorName:
        case GgufStatus::kInvalidTensorShape:
        case GgufStatus::kInvalidTensorType:
        case GgufStatus::kUnalignedTensorOffset:
        case GgufStatus::kDuplicateMetadataKey:
            return "OKK-MDL-GGUF-MALFORMED";
    }
    return "OKK-MDL-GGUF-MALFORMED";
}

ReadLimits limits_for_file_size(std::uint64_t file_size) noexcept {
    ReadLimits limits;
    limits.depth = kMaxMetadataDepth;
    limits.metadata_entries = std::min(kMaxMetadataEntries, file_size / kMinMetadataKvBytes);
    limits.value_bytes = std::min(kMaxMetadataValueBytes, file_size);
    limits.array_elements = std::min(kMaxArrayElements, file_size);
    // Retained values cost more memory than the bytes that describe them, so
    // the total ceiling stays an absolute one rather than tracking file size.
    limits.metadata_values = std::min(kMaxMetadataValues, file_size);
    return limits;
}

GgufStatus align_offset(std::uint64_t offset, std::uint64_t alignment,
                        std::uint64_t& aligned) noexcept {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return GgufStatus::kBadAlignment;
    }
    const std::uint64_t remainder = offset % alignment;
    if (remainder == 0) {
        aligned = offset;
        return GgufStatus::kOk;
    }
    const std::uint64_t padding = alignment - remainder;
    if (offset > std::numeric_limits<std::uint64_t>::max() - padding) {
        return GgufStatus::kOffsetOverflow;
    }
    aligned = offset + padding;
    return GgufStatus::kOk;
}

GgufStatus BoundedCursor::read_view(std::uint64_t length, std::string_view& out) noexcept {
    if (!ok()) {
        return status_;
    }
    if (length > remaining()) {
        status_ = GgufStatus::kTruncated;
        return status_;
    }
    const auto start = static_cast<std::size_t>(position_);
    out = std::string_view(reinterpret_cast<const char*>(data_.data() + start),
                           static_cast<std::size_t>(length));
    position_ = static_cast<std::size_t>(position_ + length);
    return GgufStatus::kOk;
}

GgufStatus BoundedCursor::skip(std::uint64_t length) noexcept {
    if (!ok()) {
        return status_;
    }
    if (length > remaining()) {
        status_ = GgufStatus::kTruncated;
        return status_;
    }
    position_ = static_cast<std::size_t>(position_ + length);
    return GgufStatus::kOk;
}

GgufStatus GgufValueStore::reserve_span(std::uint64_t count, std::span<GgufValue>& out) {
    if (count > max_values_ || value_count_ > max_values_ - count) {
        return GgufStatus::kLimitExceeded;
    }
    chunks_.emplace_back();
    auto& chunk = chunks_.back();
    chunk.resize(static_cast<std::size_t>(count));
    out = chunk;
    value_count_ += count;
    return GgufStatus::kOk;
}

namespace {

// Reads one integer value of type `T` and widens it into the 64-bit payload.
// Signed values sign-extend, so a negative int8 keeps its value.
template <typename T>
GgufStatus read_integer(BoundedCursor& cursor, std::uint64_t& out) {
    T raw{};
    if (const GgufStatus status = cursor.read(raw); status != GgufStatus::kOk) {
        return status;
    }
    // Widen through a signed 64-bit intermediate so every signed `T` keeps its
    // sign; converting a signed character type straight to an unsigned type is
    // what bugprone-signed-char-misuse guards against, and an unsigned
    // intermediate would zero-extend instead. Unsigned `T` needs no
    // intermediate, since widening an unsigned value already zero-extends.
    if constexpr (std::is_signed_v<T>) {
        out = static_cast<std::uint64_t>(static_cast<std::int64_t>(raw));
    } else {
        out = static_cast<std::uint64_t>(raw);
    }
    return GgufStatus::kOk;
}

// Decodes one value whose type header has already been consumed. Array elements
// carry no header of their own: the array's element-type field describes them,
// so recursion passes that type down instead of reading another header.
GgufStatus parse_value_of_type(BoundedCursor& cursor, GgufValueType type,
                               const ReadLimits& limits, std::uint64_t depth,
                               GgufValueStore& store, GgufValue& out) {
    if (!cursor.ok()) {
        return cursor.status();
    }
    if (depth > limits.depth) {
        return GgufStatus::kLimitExceeded;
    }

    out = GgufValue{};
    out.type = type;

    switch (type) {
        case GgufValueType::kUint8:
            return read_integer<std::uint8_t>(cursor, out.integer);
        case GgufValueType::kInt8:
            return read_integer<std::int8_t>(cursor, out.integer);
        case GgufValueType::kUint16:
            return read_integer<std::uint16_t>(cursor, out.integer);
        case GgufValueType::kInt16:
            return read_integer<std::int16_t>(cursor, out.integer);
        case GgufValueType::kUint32:
            return read_integer<std::uint32_t>(cursor, out.integer);
        case GgufValueType::kInt32:
            return read_integer<std::int32_t>(cursor, out.integer);
        case GgufValueType::kUint64:
            return read_integer<std::uint64_t>(cursor, out.integer);
        case GgufValueType::kInt64:
            return read_integer<std::int64_t>(cursor, out.integer);
        case GgufValueType::kFloat32: {
            std::uint32_t bits = 0;
            if (const GgufStatus status = cursor.read(bits); status != GgufStatus::kOk) {
                return status;
            }
            out.integer = bits;
            return GgufStatus::kOk;
        }
        case GgufValueType::kFloat64: {
            std::uint64_t bits = 0;
            if (const GgufStatus status = cursor.read(bits); status != GgufStatus::kOk) {
                return status;
            }
            out.integer = bits;
            return GgufStatus::kOk;
        }
        case GgufValueType::kBool: {
            std::uint8_t raw = 0;
            if (const GgufStatus status = cursor.read(raw); status != GgufStatus::kOk) {
                return status;
            }
            if (raw > 1) {
                return GgufStatus::kInvalidBool;
            }
            out.integer = raw;
            return GgufStatus::kOk;
        }
        case GgufValueType::kString: {
            std::uint64_t length = 0;
            if (const GgufStatus status = cursor.read(length); status != GgufStatus::kOk) {
                return status;
            }
            if (length > limits.value_bytes) {
                return GgufStatus::kLimitExceeded;
            }
            if (const GgufStatus status = cursor.read_view(length, out.text);
                status != GgufStatus::kOk) {
                return status;
            }
            return GgufStatus::kOk;
        }
        case GgufValueType::kArray: {
            std::uint32_t raw_element_type = 0;
            if (const GgufStatus status = cursor.read(raw_element_type);
                status != GgufStatus::kOk) {
                return status;
            }
            if (!is_known_value_type(raw_element_type)) {
                return GgufStatus::kInvalidValueType;
            }
            const auto element_type = static_cast<GgufValueType>(raw_element_type);
            // Kept before the elements are read, so the declaration survives an
            // array that turned out to be empty.
            out.element_type = element_type;
            std::uint64_t count = 0;
            if (const GgufStatus status = cursor.read(count); status != GgufStatus::kOk) {
                return status;
            }
            if (count > limits.array_elements) {
                return GgufStatus::kLimitExceeded;
            }
            // Every element costs at least one input byte, so a declared count
            // larger than what is left can never be satisfied.
            if (count > cursor.remaining()) {
                return GgufStatus::kLimitExceeded;
            }
            std::span<GgufValue> chunk;
            if (const GgufStatus status = store.reserve_span(count, chunk);
                status != GgufStatus::kOk) {
                return status;
            }
            for (std::uint64_t i = 0; i < count; ++i) {
                GgufValue element;
                if (const GgufStatus status =
                        parse_value_of_type(cursor, element_type, limits, depth + 1, store,
                                            element);
                    status != GgufStatus::kOk) {
                    return status;
                }
                chunk[static_cast<std::size_t>(i)] = element;
            }
            out.elements = chunk;
            return GgufStatus::kOk;
        }
    }
    return GgufStatus::kInvalidValueType;
}

}  // namespace

GgufStatus parse_metadata_value(BoundedCursor& cursor, const ReadLimits& limits,
                                std::uint64_t depth, GgufValueStore& store,
                                GgufValue& out) {
    if (!cursor.ok()) {
        return cursor.status();
    }
    std::uint32_t raw_type = 0;
    if (const GgufStatus status = cursor.read(raw_type); status != GgufStatus::kOk) {
        return status;
    }
    if (!is_known_value_type(raw_type)) {
        return GgufStatus::kInvalidValueType;
    }
    return parse_value_of_type(cursor, static_cast<GgufValueType>(raw_type), limits, depth,
                               store, out);
}

GgufStatus parse_metadata_block(BoundedCursor& cursor, std::uint64_t declared_entries,
                                const ReadLimits& limits, GgufValueStore& store,
                                std::vector<GgufMetadataEntry>& out) {
    if (!cursor.ok()) {
        return cursor.status();
    }
    if (declared_entries > limits.metadata_entries) {
        return GgufStatus::kLimitExceeded;
    }
    // Same bound as the per-element check, applied before any allocation.
    if (declared_entries > cursor.remaining() / kMinMetadataKvBytes) {
        return GgufStatus::kLimitExceeded;
    }

    std::vector<GgufMetadataEntry> entries;
    entries.reserve(static_cast<std::size_t>(declared_entries));
    for (std::uint64_t i = 0; i < declared_entries; ++i) {
        std::uint64_t key_length = 0;
        if (const GgufStatus status = cursor.read(key_length); status != GgufStatus::kOk) {
            return status;
        }
        if (key_length > limits.value_bytes) {
            return GgufStatus::kLimitExceeded;
        }
        std::string_view key;
        if (const GgufStatus status = cursor.read_view(key_length, key);
            status != GgufStatus::kOk) {
            return status;
        }
        GgufValue value;
        if (const GgufStatus status = parse_metadata_value(cursor, limits, 0, store, value);
            status != GgufStatus::kOk) {
            return status;
        }
        entries.push_back(GgufMetadataEntry{key, value});
    }
    out = std::move(entries);
    return GgufStatus::kOk;
}

GgufStatus parse_gguf_header(BoundedCursor& cursor, const ReadLimits& limits,
                             GgufHeader& out) {
    if (!cursor.ok()) {
        return cursor.status();
    }
    std::uint32_t magic = 0;
    if (const GgufStatus status = cursor.read(magic); status != GgufStatus::kOk) {
        return status;
    }
    if (magic != kGgufMagic) {
        return GgufStatus::kBadMagic;
    }
    std::uint32_t version = 0;
    if (const GgufStatus status = cursor.read(version); status != GgufStatus::kOk) {
        return status;
    }
    if (version != kSupportedGgufVersion) {
        return GgufStatus::kUnsupportedVersion;
    }
    std::uint64_t tensor_count = 0;
    if (const GgufStatus status = cursor.read(tensor_count); status != GgufStatus::kOk) {
        return status;
    }
    std::uint64_t metadata_kv_count = 0;
    if (const GgufStatus status = cursor.read(metadata_kv_count); status != GgufStatus::kOk) {
        return status;
    }
    if (metadata_kv_count > limits.metadata_entries) {
        return GgufStatus::kLimitExceeded;
    }
    // Fail before the metadata loop allocates: every pair needs at least
    // kMinMetadataKvBytes bytes that are actually present.
    if (metadata_kv_count > cursor.remaining() / kMinMetadataKvBytes) {
        return GgufStatus::kLimitExceeded;
    }
    out.version = version;
    out.tensor_count = tensor_count;
    out.metadata_kv_count = metadata_kv_count;
    return GgufStatus::kOk;
}

}  // namespace okaki::loader