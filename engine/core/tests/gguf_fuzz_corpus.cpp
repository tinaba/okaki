#include "gguf_fuzz_corpus.h"

#include <array>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>

#include "okaki/gguf_reader.h"
#include "okaki/gguf_tensor_table.h"

namespace okaki::fuzz {

namespace {

using bytes = std::vector<std::uint8_t>;
using loader::GgufStatus;

// Alignment the base fixtures declare and pad to. The harness reads this back
// out of the metadata rather than hard-coding it, so the fixture and the
// assertion cannot drift apart.
constexpr std::uint64_t kAlignment = 32;

// Value-type codes spelled out here instead of imported, so the generator stays
// a second implementation rather than a mirror of the reader.
constexpr std::uint32_t kTypeUint32 = 4;
constexpr std::uint32_t kTypeBool = 7;
constexpr std::uint32_t kTypeString = 8;
constexpr std::uint32_t kTypeArray = 9;

// A tensor type code the reference still defines. Q4_0 is the cheapest code that
// OD-8 did not remove, which is what a base fixture needs.
constexpr std::uint32_t kTypeQ4_0 = 1;

// Tensor type codes upstream has removed or never assigned, under the ceiling.
// This is a deliberate second transcription of the list in
// docs/references/gguf-spec.md: OD-8's refresh rule re-derives it by review, so
// the production list and this one must be kept in step by a reader, not by a
// test that would only ever compare one list with itself.
constexpr std::uint32_t kRemovedTensorTypes[] = {4, 5, 31, 32, 33, 36, 37, 38};

// Size of the tensor-data region in the tensor-bearing fixture: big enough that
// both declared offsets stay inside it, small enough that enumerating every
// truncation point of the fixture stays cheap.
constexpr std::size_t kTensorDataBytes = 1024;

// --- writer --------------------------------------------------------------------

// Where a structural field sits, so a mutation can aim at a field by name
// instead of hoping a random byte lands on one.
struct FieldRef {
    std::string_view name;
    std::size_t offset = 0;
    std::size_t width = 0;
};

// Minimal little-endian writer. Independent of the reader on purpose.
class Writer {
public:
    void u8(std::uint8_t value, std::string_view name = "") {
        data_.push_back(value);
        note(name, 1);
    }

    void u32(std::uint32_t value, std::string_view name = "") {
        push(value, 4, name);
    }

    void u64(std::uint64_t value, std::string_view name = "") {
        push(value, 8, name);
    }

    void string(std::string_view value) {
        u64(value.size());
        // Reserved up front: one push_back per character would otherwise
        // reallocate once per character as the fixture grows.
        data_.reserve(data_.size() + value.size());
        for (const char character : value) {
            data_.push_back(static_cast<std::uint8_t>(character));
        }
    }

    // One tensor record. `dimension_count` must not exceed the four entries in
    // `dimensions`; a case that needs more than the reader's ceiling writes its
    // record by hand instead. Extents are signed on the wire, so a negative
    // extent is passed as its two's-complement pattern.
    void tensor(std::string_view name, std::uint32_t dimension_count,
                const std::array<std::uint64_t, 4>& dimensions, std::uint32_t type,
                std::uint64_t offset) {
        string(name);
        u32(dimension_count, "n_dims");
        for (std::uint32_t axis = 0; axis < dimension_count; ++axis) {
            u64(dimensions[axis]);
        }
        u32(type, "type");
        u64(offset, "data_offset");
    }

    void pad_to(std::uint64_t alignment) {
        while (data_.size() % alignment != 0) {
            u8(0);
        }
    }

    const bytes& data() const { return data_; }

    std::size_t size() const { return data_.size(); }

    const std::vector<FieldRef>& fields() const { return fields_; }

private:
    void push(std::uint64_t value, std::size_t width, std::string_view name) {
        for (std::size_t shift = 0; shift < width * 8; shift += 8) {
            data_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFull));
        }
        note(name, width);
    }

    // Records the field only after its bytes are on the wire, so the offset is
    // the field's own start rather than the writer's position.
    void note(std::string_view name, std::size_t width) {
        if (!name.empty()) {
            fields_.push_back(FieldRef{name, data_.size() - width, width});
        }
    }

    bytes data_;
    std::vector<FieldRef> fields_;
};

// --- base fixtures ------------------------------------------------------------

struct Base {
    bytes input;
    std::vector<FieldRef> fields;
};

void write_header(Writer& writer, std::uint64_t tensor_count, std::uint64_t kv_count) {
    writer.u32(loader::kGgufMagic, "magic");
    writer.u32(loader::kSupportedGgufVersion, "version");
    writer.u64(tensor_count, "tensor_count");
    writer.u64(kv_count, "metadata_kv_count");
}

// One key holding one uint32 value: the shape `general.alignment` has.
void key_u32(Writer& writer, std::string_view key, std::uint32_t value) {
    writer.string(key);
    writer.u32(kTypeUint32, "value_type");
    writer.u32(value, "value");
}

Base base_header_only() {
    Writer writer;
    write_header(writer, 0, 0);
    writer.pad_to(kAlignment);
    return Base{writer.data(), writer.fields()};
}

Base base_with_metadata() {
    Writer writer;
    // One key per interesting value shape, so the metadata block covers the
    // reader's whole value grammar and corruptions have somewhere to land.
    write_header(writer, /*tensor_count=*/0, /*kv_count=*/4);
    key_u32(writer, "general.alignment", kAlignment);
    writer.string("general.name");
    writer.u32(kTypeString, "value_type");
    writer.string("okaki-fuzz-base");
    writer.string("fuzz.flag");
    writer.u32(kTypeBool, "value_type");
    writer.u8(1);
    writer.string("fuzz.probe");
    writer.u32(kTypeArray, "value_type");
    writer.u32(kTypeUint32, "element_type");
    writer.u64(3, "array_count");
    writer.u32(1);
    writer.u32(2);
    writer.u32(3);
    writer.pad_to(kAlignment);
    return Base{writer.data(), writer.fields()};
}

Base base_with_tensors() {
    Writer writer;
    write_header(writer, /*tensor_count=*/2, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);

    const std::array<std::uint64_t, 4> shape_a = {64, 64, 0, 0};
    const std::array<std::uint64_t, 4> shape_b = {64, 32, 0, 0};
    writer.tensor("blk.0.weight", 2, shape_a, kTypeQ4_0, /*offset=*/0);
    writer.tensor("output.weight", 2, shape_b, kTypeQ4_0, /*offset=*/512);

    writer.pad_to(kAlignment);
    for (std::size_t index = 0; index < kTensorDataBytes; ++index) {
        writer.u8(static_cast<std::uint8_t>(index & 0xFFu));
    }
    return Base{writer.data(), writer.fields()};
}

constexpr std::size_t kBaseCount = 3;

Base build_base(std::size_t index) {
    switch (index) {
    case 0:
        return base_header_only();
    case 1:
        return base_with_metadata();
    default:
        return base_with_tensors();
    }
}

// --- adversarial shapes --------------------------------------------------------

struct Crafted {
    std::string_view mutation;
    bytes input;
    std::optional<GgufStatus> expected;
};

// A metadata key/value pair whose value is written by the caller, so a case can
// declare a length or a count that the bytes cannot back.
void value_pair(Writer& writer, std::string_view key, std::uint32_t value_type) {
    writer.string(key);
    writer.u32(value_type, "value_type");
}

bytes craft_bad_magic() {
    Writer writer;
    writer.u32(0x56554747u, "magic");  // the byte-reversed magic
    writer.u32(loader::kSupportedGgufVersion);
    writer.u64(0);
    writer.u64(0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_bad_version() {
    Writer writer;
    writer.u32(loader::kGgufMagic, "magic");
    writer.u32(2, "version");
    writer.u64(0);
    writer.u64(0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_short_header() {
    Writer writer;
    writer.u32(loader::kGgufMagic, "magic");
    writer.u32(loader::kSupportedGgufVersion, "version");
    writer.u64(0);
    // The declared key/value count never arrives.
    return writer.data();
}

bytes craft_kv_count_beyond_file() {
    Writer writer;
    write_header(writer, /*tensor_count=*/0, /*kv_count=*/1ull << 62);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_kv_count_unjustified() {
    Writer writer;
    write_header(writer, /*tensor_count=*/0, /*kv_count=*/4096);
    // Enough bytes that the file-size-derived entry ceiling is not itself the
    // reason for refusing, so the refusal comes from the count the bytes cannot
    // back rather than from a tiny file.
    for (std::size_t index = 0; index < kTensorDataBytes; ++index) {
        writer.u8(static_cast<std::uint8_t>(index & 0xFFu));
    }
    return writer.data();
}

bytes craft_string_length_huge() {
    Writer writer;
    write_header(writer, /*tensor_count=*/0, /*kv_count=*/1);
    value_pair(writer, "fuzz.long", kTypeString);
    writer.u64(~0ull, "value_length");
    writer.u8(0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_nesting_bomb() {
    Writer writer;
    write_header(writer, /*tensor_count=*/0, /*kv_count=*/1);
    value_pair(writer, "fuzz.bomb", kTypeArray);
    // Deeper than any ceiling the reader has, so the recursion must stop at the
    // depth limit instead of walking the whole shape.
    for (std::size_t level = 0; level < 40; ++level) {
        writer.u32(kTypeArray, "element_type");
        writer.u64(1, "array_count");
    }
    writer.u32(kTypeUint32);
    writer.u32(7);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_array_count_huge() {
    Writer writer;
    write_header(writer, /*tensor_count=*/0, /*kv_count=*/1);
    value_pair(writer, "fuzz.array", kTypeArray);
    writer.u32(kTypeUint32, "element_type");
    writer.u64(1ull << 40, "array_count");
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_bool_two() {
    Writer writer;
    write_header(writer, /*tensor_count=*/0, /*kv_count=*/1);
    value_pair(writer, "fuzz.flag", kTypeBool);
    writer.u8(2, "value");
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_unknown_value_type() {
    Writer writer;
    write_header(writer, /*tensor_count=*/0, /*kv_count=*/1);
    value_pair(writer, "fuzz.unknown", 99);
    writer.u32(0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_unknown_element_type() {
    Writer writer;
    write_header(writer, /*tensor_count=*/0, /*kv_count=*/1);
    value_pair(writer, "fuzz.array", kTypeArray);
    writer.u32(99, "element_type");
    writer.u64(1, "array_count");
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_name_too_long() {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    writer.tensor(std::string(loader::kMaxGgufTensorNameBytes, 'n'), 0,
                  std::array<std::uint64_t, 4>{0, 0, 0, 0}, kTypeQ4_0, /*offset=*/0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_name_with_nul() {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    // Assembled by concatenation: both std::string(const char*) and
    // std::string_view(const char*) take their length from strlen, so either one
    // built straight from the literal would silently drop everything after the
    // NUL -- the exact byte this case exists to put on the wire.
    const std::string name = std::string("blk.0") + '\0' + "weight";
    writer.tensor(name, 0, std::array<std::uint64_t, 4>{0, 0, 0, 0}, kTypeQ4_0, /*offset=*/0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_names_duplicate() {
    Writer writer;
    write_header(writer, /*tensor_count=*/2, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    const std::array<std::uint64_t, 4> empty = {0, 0, 0, 0};
    writer.tensor("blk.0.weight", 0, empty, kTypeQ4_0, /*offset=*/0);
    writer.tensor("blk.0.weight", 0, empty, kTypeQ4_0, /*offset=*/0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_too_many_dimensions() {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    // Written by hand rather than through Writer::tensor, whose dimensions array
    // holds exactly the reader's ceiling and cannot express one more.
    writer.string("blk.0.weight");
    writer.u32(loader::kMaxGgufTensorDimensions + 1u, "n_dims");
    for (std::size_t axis = 0; axis <= loader::kMaxGgufTensorDimensions; ++axis) {
        writer.u64(1, "extent");
    }
    writer.u32(kTypeQ4_0, "type");
    writer.u64(0, "data_offset");
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_negative_extent() {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    writer.tensor("blk.0.weight", 2, std::array<std::uint64_t, 4>{~0ull, 4, 0, 0}, kTypeQ4_0,
                  /*offset=*/0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_product_overflow() {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    // Two 2^32 extents: individually representable, jointly far past a signed
    // element count.
    writer.tensor("blk.0.weight", 2, std::array<std::uint64_t, 4>{1ull << 32, 1ull << 32, 0, 0},
                  kTypeQ4_0, /*offset=*/0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_type_above_ceiling() {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    writer.tensor("blk.0.weight", 0, std::array<std::uint64_t, 4>{0, 0, 0, 0},
                  loader::kMaxGgufTensorType + 1u, /*offset=*/0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_type_removed(std::uint32_t type) {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    writer.tensor("blk.0.weight", 2, std::array<std::uint64_t, 4>{64, 64, 0, 0}, type,
                  /*offset=*/0);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_count_unjustified() {
    Writer writer;
    write_header(writer, /*tensor_count=*/4096, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    writer.pad_to(kAlignment);
    return writer.data();
}

bytes craft_tensor_offset_unaligned() {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    writer.tensor("blk.0.weight", 0, std::array<std::uint64_t, 4>{0, 0, 0, 0}, kTypeQ4_0,
                  /*offset=*/3);
    writer.pad_to(kAlignment);
    for (std::size_t index = 0; index < 64; ++index) {
        writer.u8(static_cast<std::uint8_t>(index));
    }
    return writer.data();
}

bytes craft_tensor_offset_past_end() {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", kAlignment);
    writer.tensor("blk.0.weight", 0, std::array<std::uint64_t, 4>{0, 0, 0, 0}, kTypeQ4_0,
                  /*offset=*/1ull << 40);
    writer.pad_to(kAlignment);
    for (std::size_t index = 0; index < 64; ++index) {
        writer.u8(static_cast<std::uint8_t>(index));
    }
    return writer.data();
}

bytes craft_tensor_file_with_alignment(std::uint64_t alignment) {
    Writer writer;
    write_header(writer, /*tensor_count=*/1, /*kv_count=*/1);
    key_u32(writer, "general.alignment", static_cast<std::uint32_t>(alignment));
    writer.tensor("blk.0.weight", 0, std::array<std::uint64_t, 4>{0, 0, 0, 0}, kTypeQ4_0,
                  /*offset=*/0);
    writer.pad_to(kAlignment);
    return writer.data();
}

}  // namespace

std::string_view class_name(CaseClass kind) noexcept {
    switch (kind) {
    case CaseClass::kTruncated:
        return "truncated";
    case CaseClass::kMalformed:
        return "malformed";
    case CaseClass::kAdversarial:
        return "adversarial";
    default:
        return "unknown";
    }
}

std::uint64_t Random::next() noexcept {
    state_ += 0x9E3779B97F4A7C15ull;
    std::uint64_t value = state_;
    value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
    value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
    return value ^ (value >> 31);
}

std::uint64_t Random::below(std::uint64_t bound) noexcept {
    if (bound == 0) {
        return 0;
    }
    return next() % bound;
}

namespace {

// --- truncated class -----------------------------------------------------------

// Every byte prefix of every base fixture. Exhaustive and seed-independent, so a
// smaller run keeps full truncation coverage: the interesting boundary is always
// "one byte fewer", and that boundary is enumerated rather than sampled.
std::vector<FuzzCase> truncated_cases() {
    std::vector<FuzzCase> cases;
    for (std::size_t index = 0; index < kBaseCount; ++index) {
        const Base base = build_base(index);
        // Starting at one rather than zero: a zero-length input never reaches the
        // header, so it is already covered by the empty-input case in the driver.
        // The cut walks the buffer as an iterator instead of an index, because
        // adding a `std::size_t` to an iterator narrows to the signed
        // `difference_type` and the engine's clang-tidy gate rejects that.
        for (bytes::const_iterator cut = base.input.begin(); cut != base.input.end(); ++cut) {
            FuzzCase fuzz_case;
            fuzz_case.kind = CaseClass::kTruncated;
            fuzz_case.mutation = "truncate-prefix";
            fuzz_case.input.assign(base.input.begin(), std::next(cut));
            cases.push_back(std::move(fuzz_case));
        }
    }
    return cases;
}

// --- malformed class -----------------------------------------------------------

// Overwrites `width` bytes at `offset` with a seeded pattern. A zeroed or all-ones
// payload is chosen as often as a random one, because those two are what a
// half-written file and a bad-sector read actually look like.
void corrupt_range(Random& random, bytes& input, const FieldRef& field) {
    if (field.offset + field.width > input.size()) {
        return;
    }
    const std::uint64_t style = random.below(3);
    for (std::size_t index = 0; index < field.width; ++index) {
        std::uint8_t replacement = 0;
        if (style == 0) {
            replacement = static_cast<std::uint8_t>(random.below(256));
        } else if (style == 1) {
            replacement = 0xFF;
        }
        input[field.offset + index] = replacement;
    }
}

std::vector<FuzzCase> malformed_cases(Random& random, std::uint64_t mutations_per_class,
                                      const std::vector<Base>& bases) {
    std::vector<FuzzCase> cases;
    if (bases.empty()) {
        return cases;
    }
    for (std::uint64_t mutation = 0; mutation < mutations_per_class; ++mutation) {
        const std::size_t base_index = static_cast<std::size_t>(random.below(bases.size()));
        const Base& base = bases[base_index];

        FuzzCase fuzz_case;
        fuzz_case.kind = CaseClass::kMalformed;
        fuzz_case.input = base.input;

        switch (random.below(4)) {
        case 0: {
            // A single flipped byte, at a random position.
            fuzz_case.mutation = "flip-byte";
            if (!fuzz_case.input.empty()) {
                const std::size_t position =
                    static_cast<std::size_t>(random.below(fuzz_case.input.size()));
                fuzz_case.input[position] ^= static_cast<std::uint8_t>(1ull << random.below(8));
            }
            break;
        }
        case 1: {
            // A named field replaced wholesale. This is the mutation that reaches
            // counts, type codes and offsets, which a byte flip rarely does.
            fuzz_case.mutation = "corrupt-field";
            if (!base.fields.empty()) {
                const std::size_t pick = static_cast<std::size_t>(random.below(base.fields.size()));
                corrupt_range(random, fuzz_case.input, base.fields[pick]);
            }
            break;
        }
        case 2: {
            // A random cut, which is the truncation class sampled rather than
            // enumerated.
            fuzz_case.mutation = "truncate-random";
            const std::size_t length =
                static_cast<std::size_t>(random.below(fuzz_case.input.size() + 1));
            fuzz_case.input.resize(length);
            break;
        }
        default: {
            // Trailing garbage, which is what a partially written file looks like.
            fuzz_case.mutation = "append-garbage";
            const std::uint64_t extra = random.below(16) + 1;
            fuzz_case.input.reserve(fuzz_case.input.size() + static_cast<std::size_t>(extra));
            for (std::uint64_t index = 0; index < extra; ++index) {
                fuzz_case.input.push_back(static_cast<std::uint8_t>(random.below(256)));
            }
            break;
        }
        }
        cases.push_back(std::move(fuzz_case));
    }
    return cases;
}

// --- adversarial class ---------------------------------------------------------

std::vector<Crafted> crafted_shapes() {
    std::vector<Crafted> shapes;
    shapes.push_back({"bad-magic", craft_bad_magic(), GgufStatus::kBadMagic});
    shapes.push_back({"bad-version", craft_bad_version(), GgufStatus::kUnsupportedVersion});
    shapes.push_back({"short-header", craft_short_header(), GgufStatus::kTruncated});
    shapes.push_back({"kv-count-beyond-file", craft_kv_count_beyond_file(),
                      GgufStatus::kLimitExceeded});
    shapes.push_back({"kv-count-unjustified", craft_kv_count_unjustified(),
                      GgufStatus::kLimitExceeded});
    shapes.push_back({"string-length-huge", craft_string_length_huge(),
                      GgufStatus::kLimitExceeded});
    shapes.push_back({"nesting-bomb", craft_nesting_bomb(), GgufStatus::kLimitExceeded});
    shapes.push_back({"array-count-huge", craft_array_count_huge(), GgufStatus::kLimitExceeded});
    shapes.push_back({"bool-two", craft_bool_two(), GgufStatus::kInvalidBool});
    shapes.push_back({"unknown-value-type", craft_unknown_value_type(),
                      GgufStatus::kInvalidValueType});
    shapes.push_back({"unknown-element-type", craft_unknown_element_type(),
                      GgufStatus::kInvalidValueType});

    shapes.push_back({"tensor-name-too-long", craft_tensor_name_too_long(),
                      GgufStatus::kInvalidTensorName});
    shapes.push_back({"tensor-name-embedded-nul", craft_tensor_name_with_nul(),
                      GgufStatus::kInvalidTensorName});
    shapes.push_back({"tensor-names-duplicate", craft_tensor_names_duplicate(),
                      GgufStatus::kDuplicateTensorName});
    shapes.push_back({"tensor-too-many-dimensions", craft_tensor_too_many_dimensions(),
                      GgufStatus::kInvalidTensorShape});
    shapes.push_back({"tensor-negative-extent", craft_tensor_negative_extent(),
                      GgufStatus::kInvalidTensorShape});
    shapes.push_back({"tensor-product-overflow", craft_tensor_product_overflow(),
                      GgufStatus::kInvalidTensorShape});
    shapes.push_back({"tensor-type-above-ceiling", craft_tensor_type_above_ceiling(),
                      GgufStatus::kInvalidTensorType});
    for (const std::uint32_t removed : kRemovedTensorTypes) {
        shapes.push_back({"tensor-type-removed", craft_tensor_type_removed(removed),
                          GgufStatus::kInvalidTensorType});
    }
    shapes.push_back({"tensor-count-unjustified", craft_tensor_count_unjustified(),
                      GgufStatus::kLimitExceeded});
    shapes.push_back({"tensor-offset-unaligned", craft_tensor_offset_unaligned(),
                      GgufStatus::kUnalignedTensorOffset});
    shapes.push_back({"tensor-offset-past-end", craft_tensor_offset_past_end(),
                      GgufStatus::kOffsetOutOfRange});
    // Both refusals of the alignment the model declares. `general.alignment` is
    // read from the metadata and passed to the tensor-table parser, so a file can
    // reach the check without the parser knowing anything about metadata keys.
    shapes.push_back({"alignment-not-power-of-two", craft_tensor_file_with_alignment(24),
                      GgufStatus::kBadAlignment});
    shapes.push_back({"alignment-zero", craft_tensor_file_with_alignment(0),
                      GgufStatus::kBadAlignment});
    return shapes;
}

// Corruptions of a base fixture aimed at one named field with a random 64-bit
// pattern. No expected status: the claim is only that the parser refuses or
// accepts it without faulting, and without allocating without bound.
std::vector<FuzzCase> random_extremes(Random& random, const std::vector<Base>& bases,
                                      std::uint64_t per_class) {
    std::vector<FuzzCase> cases;
    if (bases.empty()) {
        return cases;
    }
    for (std::uint64_t mutation = 0; mutation < per_class; ++mutation) {
        const std::size_t base_index = static_cast<std::size_t>(random.below(bases.size()));
        const Base& base = bases[base_index];
        if (base.fields.empty()) {
            continue;
        }
        FuzzCase fuzz_case;
        fuzz_case.kind = CaseClass::kAdversarial;
        fuzz_case.mutation = "extreme-field";
        fuzz_case.input = base.input;
        const std::size_t pick = static_cast<std::size_t>(random.below(base.fields.size()));
        const FieldRef& field = base.fields[pick];
        const std::uint64_t pattern = random.next();
        for (std::size_t index = 0; index < field.width; ++index) {
            const std::size_t position = field.offset + index;
            if (position >= fuzz_case.input.size()) {
                break;
            }
            fuzz_case.input[position] = static_cast<std::uint8_t>((pattern >> (index * 8)) & 0xFFull);
        }
        cases.push_back(std::move(fuzz_case));
    }
    return cases;
}

}  // namespace

Corpus build_corpus(std::uint64_t seed, std::uint64_t mutations_per_class) {
    Random random(seed);

    std::vector<Base> bases;
    bases.reserve(kBaseCount);
    for (std::size_t index = 0; index < kBaseCount; ++index) {
        bases.push_back(build_base(index));
    }

    Corpus corpus;
    corpus.seed = seed;
    corpus.cases = truncated_cases();
    for (FuzzCase& fuzz_case : malformed_cases(random, mutations_per_class, bases)) {
        corpus.cases.push_back(std::move(fuzz_case));
    }
    for (const Crafted& shape : crafted_shapes()) {
        FuzzCase fuzz_case;
        fuzz_case.kind = CaseClass::kAdversarial;
        fuzz_case.mutation = shape.mutation;
        fuzz_case.input = shape.input;
        fuzz_case.expected = shape.expected;
        corpus.cases.push_back(std::move(fuzz_case));
    }
    for (FuzzCase& fuzz_case : random_extremes(random, bases, mutations_per_class / 4)) {
        corpus.cases.push_back(std::move(fuzz_case));
    }

    for (const FuzzCase& fuzz_case : corpus.cases) {
        corpus.cases_per_class[static_cast<std::size_t>(fuzz_case.kind)] += 1;
        corpus.input_bytes += fuzz_case.input.size();
    }
    return corpus;
}

}  // namespace okaki::fuzz