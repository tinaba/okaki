// GGUF metadata extraction — see include/okaki/gguf_metadata.h for the contract.
#include "okaki/gguf_metadata.h"

#include <cstddef>
#include <limits>
#include <type_traits>

namespace okaki::loader {
namespace {

// The key namespace this extraction reads. Each string is one entry of the
// observation `gguf-spec-metadata-keys` in docs/references/gguf-spec.md; adding
// or changing a key here means re-deriving that record, not editing this table.
enum KeySlot : std::uint8_t {
    kSlotArchitecture = 0,
    kSlotQuantizationVersion,
    kSlotFileType,
    kSlotTokenizerModel,
    kSlotTokens,
    kSlotMerges,
    kSlotBosTokenId,
    kSlotEosTokenId,
    kSlotChatTemplate,
    kSlotCount,
};

struct KeyDescriptor {
    std::string_view key;
    KeySlot slot;
};

constexpr KeyDescriptor kKeys[] = {
    {"general.architecture", kSlotArchitecture},
    {"general.quantization_version", kSlotQuantizationVersion},
    {"general.file_type", kSlotFileType},
    {"tokenizer.ggml.model", kSlotTokenizerModel},
    {"tokenizer.ggml.tokens", kSlotTokens},
    {"tokenizer.ggml.merges", kSlotMerges},
    {"tokenizer.ggml.bos_token_id", kSlotBosTokenId},
    {"tokenizer.ggml.eos_token_id", kSlotEosTokenId},
    {"tokenizer.chat_template", kSlotChatTemplate},
};
static_assert(kSlotCount == std::size(kKeys));

// The eight value types that carry an integer. A boolean, a float, a string and
// an array are not integers however their bits might round-trip, and the format
// lets a writer pick any of the integer widths for the same logical field, so
// all eight are accepted and the width is checked against the destination.
bool is_integer_type(GgufValueType type) noexcept {
    switch (type) {
        case GgufValueType::kUint8:
        case GgufValueType::kInt8:
        case GgufValueType::kUint16:
        case GgufValueType::kInt16:
        case GgufValueType::kUint32:
        case GgufValueType::kInt32:
        case GgufValueType::kUint64:
        case GgufValueType::kInt64:
            return true;
        case GgufValueType::kFloat32:
        case GgufValueType::kFloat64:
        case GgufValueType::kBool:
        case GgufValueType::kString:
        case GgufValueType::kArray:
            return false;
    }
    return false;
}

// A negative integer, judged at the width the wire actually declared. The reader
// sign-extends every signed value into `GgufValue::integer`, so the sign bit of
// the declared width — not of the widened 64-bit store — is what says whether
// the writer meant a negative number.
bool is_negative_integer(const GgufValue& value) noexcept {
    switch (value.type) {
        case GgufValueType::kInt8:
            return (value.integer & 0x80ull) != 0;
        case GgufValueType::kInt16:
            return (value.integer & 0x8000ull) != 0;
        case GgufValueType::kInt32:
            return (value.integer & 0x8000'0000ull) != 0;
        case GgufValueType::kInt64:
            return (value.integer & 0x8000'0000'0000'0000ull) != 0;
        default:
            return false;
    }
}

// Reads one integer field into `out`, whose type sets the ceiling: a writer that
// declared a wider type than the field holds is reported rather than silently
// truncated. `out` is left untouched on any rejection.
template <typename Dest>
    requires std::is_unsigned_v<Dest>
FieldPresence take_integer(const GgufValue& value, Dest& out) noexcept {
    if (!is_integer_type(value.type)) {
        return FieldPresence::kUnexpectedType;
    }
    if (is_negative_integer(value)) {
        return FieldPresence::kInvalidValue;
    }
    if (value.integer > static_cast<std::uint64_t>(std::numeric_limits<Dest>::max())) {
        return FieldPresence::kInvalidValue;
    }
    out = static_cast<Dest>(value.integer);
    return FieldPresence::kPresent;
}

// Reads one string field. The bytes are not copied: the summary borrows them,
// exactly as the reader does.
FieldPresence take_text(const GgufValue& value, std::string_view& out) noexcept {
    if (value.type != GgufValueType::kString) {
        return FieldPresence::kUnexpectedType;
    }
    out = value.text;
    return FieldPresence::kPresent;
}

// As take_text, with okaki's own ceiling on an identifier field. The candidate is
// held locally so an over-long value is reported without reaching `out`.
FieldPresence take_identifier(const GgufValue& value, std::string_view& out) noexcept {
    std::string_view candidate;
    const FieldPresence presence = take_text(value, candidate);
    if (presence != FieldPresence::kPresent) {
        return presence;
    }
    if (candidate.size() > kMaxIdentifierBytes) {
        return FieldPresence::kInvalidValue;
    }
    out = candidate;
    return FieldPresence::kPresent;
}

// True for the identifiers the format constrains to `[a-z0-9]+`: a non-empty
// name whose every byte is a lower-case letter or a digit.
// The alphabet an identifier field may use: letters, digits and the three
// separators converters actually emit between them. Anything else — whitespace,
// a control character, a quote, a path or header separator, a non-ASCII byte —
// means the field is not a machine identifier, and it is reported rather than
// filtered. Case is not restricted: the field is reported verbatim and never
// used as a key or a path by this layer, so refusing a writer that capitalised
// its own name would only break ingest. Named distinctly from the chat-template
// parser's is_plain_identifier so unity (jumbo) batches stay link-clean.
bool is_plain_field_name(std::string_view name) noexcept {
    if (name.empty()) {
        return false;
    }
    for (const char c : name) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool digit = c >= '0' && c <= '9';
        const bool separator = c == '.' || c == '_' || c == '-';
        if (!letter && !digit && !separator) {
            return false;
        }
    }
    return true;
}

// Reads an array field's element count. An array carries two descriptions of its
// contents that can disagree — the element type the file declared for it, and
// the elements the reader actually parsed — so both are checked. The declaration
// is what decides an empty array: an array of the wrong declared type is a wrong
// type even when it holds nothing.
FieldPresence take_array_count(const GgufValue& value, GgufValueType element_type,
                               std::uint64_t& out) noexcept {
    if (value.type != GgufValueType::kArray) {
        return FieldPresence::kUnexpectedType;
    }
    if (value.element_type != element_type) {
        return FieldPresence::kUnexpectedType;
    }
    for (const GgufValue& element : value.elements) {
        if (element.type != element_type) {
            return FieldPresence::kUnexpectedType;
        }
    }
    out = value.elements.size();
    return FieldPresence::kPresent;
}

void apply(KeySlot slot, const GgufValue& value, GgufModelSummary& summary) noexcept {
    switch (slot) {
        case kSlotArchitecture: {
            std::string_view candidate;
            FieldPresence presence = take_identifier(value, candidate);
            // Bounded, but not shaped like an identifier: reported as an invalid
            // value rather than accepted and filtered downstream.
            if (presence == FieldPresence::kPresent && !is_plain_field_name(candidate)) {
                presence = FieldPresence::kInvalidValue;
            }
            summary.architecture_presence = presence;
            if (presence == FieldPresence::kPresent) {
                summary.architecture = candidate;
            }
            break;
        }
        case kSlotQuantizationVersion:
            summary.quantization_version_presence =
                take_integer(value, summary.quantization_version);
            break;
        case kSlotFileType:
            summary.file_type_presence = take_integer(value, summary.file_type);
            break;
        case kSlotTokenizerModel: {
            std::string_view candidate;
            FieldPresence presence = take_identifier(value, candidate);
            if (presence == FieldPresence::kPresent && !is_plain_field_name(candidate)) {
                presence = FieldPresence::kInvalidValue;
            }
            summary.tokenizer_model_presence = presence;
            if (presence == FieldPresence::kPresent) {
                summary.tokenizer_model = candidate;
            }
            break;
        }
        case kSlotTokens:
            summary.vocabulary_size_presence =
                take_array_count(value, GgufValueType::kString, summary.vocabulary_size);
            break;
        case kSlotMerges:
            summary.merge_count_presence =
                take_array_count(value, GgufValueType::kString, summary.merge_count);
            break;
        case kSlotBosTokenId:
            summary.bos_token_id_presence = take_integer(value, summary.bos_token_id);
            break;
        case kSlotEosTokenId:
            summary.eos_token_id_presence = take_integer(value, summary.eos_token_id);
            break;
        case kSlotChatTemplate:
            // Verbatim: no length bound of okaki's own beyond the reader's, and no
            // normalisation, so a digest taken later covers the declared bytes.
            summary.chat_template_presence = take_text(value, summary.chat_template);
            break;
        case kSlotCount:
            break;
    }
}

}  // namespace

GgufStatus extract_model_summary(std::span<const GgufMetadataEntry> entries,
                                 GgufModelSummary& out) noexcept {
    // Built locally so a rejected call leaves the caller's summary untouched.
    GgufModelSummary summary;
    // One bit per key okaki reads. `kSlotCount` is at most 64, so the mask never
    // needs more than one word; the static_assert above keeps that true.
    std::uint64_t seen = 0;
    bool duplicate = false;

    for (const GgufMetadataEntry& entry : entries) {
        for (const KeyDescriptor& descriptor : kKeys) {
            if (entry.key != descriptor.key) {
                continue;
            }
            const std::uint64_t bit =
                std::uint64_t{1} << static_cast<unsigned>(descriptor.slot);
            if ((seen & bit) != 0) {
                duplicate = true;
                break;
            }
            seen |= bit;
            apply(descriptor.slot, entry.value, summary);
            break;
        }
        if (duplicate) {
            break;
        }
    }

    if (duplicate) {
        return GgufStatus::kDuplicateMetadataKey;
    }
    out = summary;
    return GgufStatus::kOk;
}

}  // namespace okaki::loader
