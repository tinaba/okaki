// GGUF tensor-table parsing — see include/okaki/gguf_tensor_table.h for the
// contract.
#include "okaki/gguf_tensor_table.h"

#include <algorithm>
#include <limits>
#include <unordered_set>
#include <utility>

namespace okaki::loader {

namespace {

// Largest element count that still fits in a signed count, which is what
// downstream sizing and the reference implementation both use.
constexpr std::uint64_t kMaxElementCount =
    static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());

// Validates one tensor name: bounded length, and no embedded NUL so the name
// survives unchanged when a consumer needs a NUL-terminated form.
GgufStatus validate_tensor_name(std::string_view name) {
    // `>=` rather than `>`: the reference writer rejects a name that does not
    // leave room for a terminator inside the fixed-size name buffer.
    if (name.size() >= kMaxGgufTensorNameBytes) {
        return GgufStatus::kInvalidTensorName;
    }
    if (name.find('\0') != std::string_view::npos) {
        return GgufStatus::kInvalidTensorName;
    }
    return GgufStatus::kOk;
}

// Reads one record's shape into `info`. Extents are signed on the wire, so a
// value with the top bit set would arrive negative and is rejected rather than
// reinterpreted as a huge unsigned extent.
GgufStatus parse_tensor_shape(BoundedCursor& cursor, GgufTensorInfo& info) {
    std::uint32_t dimension_count = 0;
    if (const GgufStatus status = cursor.read(dimension_count); status != GgufStatus::kOk) {
        return status;
    }
    if (dimension_count > kMaxGgufTensorDimensions) {
        return GgufStatus::kInvalidTensorShape;
    }

    std::uint64_t product = 1;
    for (std::uint32_t axis = 0; axis < dimension_count; ++axis) {
        std::int64_t extent = 0;
        if (const GgufStatus status = cursor.read(extent); status != GgufStatus::kOk) {
            return status;
        }
        if (extent < 0) {
            return GgufStatus::kInvalidTensorShape;
        }
        const auto width = static_cast<std::uint64_t>(extent);
        // Skipping unit extents keeps them from masking an overflow that a real
        // dimension would have exposed.
        if (width > 1 && product > kMaxElementCount / width) {
            return GgufStatus::kInvalidTensorShape;
        }
        product *= width;
        info.dimensions[axis] = width;
    }
    info.dimension_count = dimension_count;
    info.element_count = product;
    return GgufStatus::kOk;
}

}  // namespace

TensorTableLimits tensor_limits_for_file_size(std::uint64_t file_size) noexcept {
    TensorTableLimits limits;
    limits.tensors = std::min(kMaxTensorEntries, file_size / kMinTensorRecordBytes);
    return limits;
}

GgufStatus parse_tensor_table(BoundedCursor& cursor, std::uint64_t declared_tensors,
                              const TensorTableLimits& limits, std::uint64_t alignment,
                              GgufTensorTable& out) {
    if (!cursor.ok()) {
        return cursor.status();
    }
    if (declared_tensors > limits.tensors) {
        return GgufStatus::kLimitExceeded;
    }
    // Fail before the loop allocates: every record needs at least
    // kMinTensorRecordBytes bytes that are actually present.
    if (declared_tensors > cursor.remaining() / kMinTensorRecordBytes) {
        return GgufStatus::kLimitExceeded;
    }

    std::vector<GgufTensorInfo> tensors;
    tensors.reserve(static_cast<std::size_t>(declared_tensors));
    // Names are compared by content, so a loader can reject a file that would
    // silently shadow one tensor with another.
    std::unordered_set<std::string_view> seen_names;
    seen_names.reserve(static_cast<std::size_t>(declared_tensors));

    for (std::uint64_t index = 0; index < declared_tensors; ++index) {
        std::uint64_t name_length = 0;
        if (const GgufStatus status = cursor.read(name_length); status != GgufStatus::kOk) {
            return status;
        }
        std::string_view name;
        if (const GgufStatus status = cursor.read_view(name_length, name);
            status != GgufStatus::kOk) {
            return status;
        }
        if (const GgufStatus status = validate_tensor_name(name); status != GgufStatus::kOk) {
            return status;
        }
        if (!seen_names.insert(name).second) {
            return GgufStatus::kDuplicateTensorName;
        }

        GgufTensorInfo info{};
        info.name = name;
        if (const GgufStatus status = parse_tensor_shape(cursor, info);
            status != GgufStatus::kOk) {
            return status;
        }

        std::uint32_t type = 0;
        if (const GgufStatus status = cursor.read(type); status != GgufStatus::kOk) {
            return status;
        }
        if (type > kMaxGgufTensorType) {
            return GgufStatus::kInvalidTensorType;
        }
        info.type = type;

        if (const GgufStatus status = cursor.read(info.data_offset);
            status != GgufStatus::kOk) {
            return status;
        }
        tensors.push_back(info);
    }

    // The tensor-data region starts at the first aligned boundary after the
    // table; the padding belongs to the file, not to any tensor.
    const std::uint64_t total_bytes =
        static_cast<std::uint64_t>(cursor.position()) + cursor.remaining();
    std::uint64_t data_start = 0;
    if (const GgufStatus status = align_offset(cursor.position(), alignment, data_start);
        status != GgufStatus::kOk) {
        return status;
    }
    if (data_start > total_bytes) {
        return GgufStatus::kTruncated;
    }

    const std::uint64_t region_bytes = total_bytes - data_start;
    for (GgufTensorInfo& info : tensors) {
        if (info.data_offset % alignment != 0) {
            return GgufStatus::kUnalignedTensorOffset;
        }
        // Written this way so the addition cannot wrap: the offset may only
        // reach as far as the end of the input.
        if (info.data_offset > region_bytes) {
            return GgufStatus::kOffsetOutOfRange;
        }
        info.file_offset = data_start + info.data_offset;
    }

    // Leave the cursor at the tensor-data region so the caller reads tensor
    // bytes without recomputing the padding.
    if (const GgufStatus status = cursor.skip(data_start - cursor.position());
        status != GgufStatus::kOk) {
        return status;
    }

    out.tensors = std::move(tensors);
    out.tensor_data_offset = data_start;
    return GgufStatus::kOk;
}

}  // namespace okaki::loader