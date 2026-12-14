// Tokenizer vocabulary load — see include/okaki/tokenizer.h for the contract.
#include "okaki/tokenizer.h"

#include "okaki/bpe_merges.h"

#include <cstddef>
#include <limits>
#include <type_traits>
#include <utility>

namespace okaki::loader {
namespace {

// The key namespace this load reads. `tokenizer.ggml.model`, `.tokens` and
// `.merges` overlap `gguf_metadata.cpp`'s table on purpose: the summary reports
// them for the control plane, and this load has to judge the same keys to decide
// whether the vocabulary is loadable. Each string is one entry of the observation
// `gguf-spec-metadata-keys` in docs/references/gguf-spec.md.
//
// Scoped, and named apart from `gguf_metadata.cpp`'s `KeySlot`/`KeyDescriptor`,
// rather than left in an anonymous namespace: a unity build concatenates the two
// files into one translation unit, where both anonymous namespaces are the same
// scope, and an unscoped enum there would redeclare its enumerators.
enum class TokenizerKeySlot : std::uint8_t {
    kModel = 0,
    kTokens,
    kScores,
    kTokenType,
    kMerges,
    kAddedTokens,
    kBosTokenId,
    kEosTokenId,
    kUnknownTokenId,
    kSeparatorTokenId,
    kPaddingTokenId,
    kCount,
};
static_assert(static_cast<std::uint64_t>(TokenizerKeySlot::kCount) <= 64);

struct TokenizerKeyDescriptor {
    std::string_view key;
    TokenizerKeySlot slot;
};

constexpr TokenizerKeyDescriptor kTokenizerKeys[] = {
    {"tokenizer.ggml.model", TokenizerKeySlot::kModel},
    {"tokenizer.ggml.tokens", TokenizerKeySlot::kTokens},
    {"tokenizer.ggml.scores", TokenizerKeySlot::kScores},
    {"tokenizer.ggml.token_type", TokenizerKeySlot::kTokenType},
    {"tokenizer.ggml.merges", TokenizerKeySlot::kMerges},
    {"tokenizer.ggml.added_tokens", TokenizerKeySlot::kAddedTokens},
    {"tokenizer.ggml.bos_token_id", TokenizerKeySlot::kBosTokenId},
    {"tokenizer.ggml.eos_token_id", TokenizerKeySlot::kEosTokenId},
    {"tokenizer.ggml.unknown_token_id", TokenizerKeySlot::kUnknownTokenId},
    {"tokenizer.ggml.separator_token_id", TokenizerKeySlot::kSeparatorTokenId},
    {"tokenizer.ggml.padding_token_id", TokenizerKeySlot::kPaddingTokenId},
};
static_assert(static_cast<std::size_t>(TokenizerKeySlot::kCount) == std::size(kTokenizerKeys));

// The eight value types that carry an integer, and the sign rule for them, are
// the same ones `gguf_metadata.cpp` applies; named apart so unity (jumbo)
// batches, which concatenate translation units, stay link-clean.
bool tokenizer_value_is_integer(GgufValueType type) noexcept {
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

// A negative integer, judged at the width the wire actually declared, because the
// reader sign-extends every signed value into `GgufValue::integer`.
bool tokenizer_negative_integer(const GgufValue& value) noexcept {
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

// Reads one special-token id. The width is not a policy choice: a writer that
// declared a wider type than `std::uint32_t` holds, or a negative one, is
// reported rather than truncated.
FieldPresence take_tokenizer_id(const GgufValue& value, std::uint32_t& out) noexcept {
    if (!tokenizer_value_is_integer(value.type)) {
        return FieldPresence::kUnexpectedType;
    }
    if (tokenizer_negative_integer(value)) {
        return FieldPresence::kInvalidValue;
    }
    if (value.integer >
        static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
        return FieldPresence::kInvalidValue;
    }
    out = static_cast<std::uint32_t>(value.integer);
    return FieldPresence::kPresent;
}

// The element types one array key may declare. `scores` is written `float32` by
// every converter, but the format's own guidance is that readers support both
// float widths, and this layer never interprets a score, so accepting `float64`
// costs nothing and refuses no valid file.
enum class ArrayKind : std::uint8_t {
    kString,
    kFloat,
    kInteger,
};

bool element_type_allowed(GgufValueType type, ArrayKind kind) noexcept {
    switch (kind) {
        case ArrayKind::kString:
            return type == GgufValueType::kString;
        case ArrayKind::kFloat:
            return type == GgufValueType::kFloat32 || type == GgufValueType::kFloat64;
        case ArrayKind::kInteger:
            return tokenizer_value_is_integer(type);
    }
    return false;
}

// Reads one array key. An array carries two descriptions of its contents that
// can disagree — the element type the file declared for it and the elements the
// reader actually parsed — so both are checked, and the declaration is what
// decides an empty array.
FieldPresence take_tokenizer_array(const GgufValue& value, ArrayKind kind,
                                   std::span<const GgufValue>& out) noexcept {
    if (value.type != GgufValueType::kArray) {
        return FieldPresence::kUnexpectedType;
    }
    if (!element_type_allowed(value.element_type, kind)) {
        return FieldPresence::kUnexpectedType;
    }
    for (const GgufValue& element : value.elements) {
        if (!element_type_allowed(element.type, kind)) {
            return FieldPresence::kUnexpectedType;
        }
    }
    out = value.elements;
    return FieldPresence::kPresent;
}

// Maps a refused merge-table load onto the tokenizer status to report. The
// shape group is a bad file — `kMalformedMergeElement` — and the semantic group
// is the vocabulary-okaki-refuses-to-apply judgment `kMergeDependent` carries
// (#157 Q2, OD-10). The first three cases are unreachable through this load,
// which judges duplicate keys, element types, and array lengths before the
// table runs; they are mapped for completeness so every status has an answer.
TokenizerStatus merge_rejection_status(BpeMergeStatus status) noexcept {
    switch (status) {
        case BpeMergeStatus::kUnexpectedType:
        case BpeMergeStatus::kEmptyElement:
        case BpeMergeStatus::kMissingSeparator:
        case BpeMergeStatus::kMultipleSeparators:
        case BpeMergeStatus::kEmptyPiece:
        case BpeMergeStatus::kTokenTypeMismatch:
        case BpeMergeStatus::kDuplicateMetadataKey:
            return TokenizerStatus::kMalformedMergeElement;
        case BpeMergeStatus::kUnresolvablePiece:
        case BpeMergeStatus::kDuplicatePair:
        case BpeMergeStatus::kReservedResultType:
            return TokenizerStatus::kMergeDependent;
        case BpeMergeStatus::kOk:
            break;
    }
    // Unreachable: `kOk` never reaches here. Reported as the narrower of the
    // two codes so a future misuse cannot silently widen what the load accepts.
    return TokenizerStatus::kMalformedMergeElement;
}

// One `token_type` entry: an integer in the closed set the format enumerates.
bool is_known_token_type(const GgufValue& value) noexcept {
    if (!tokenizer_value_is_integer(value.type) || tokenizer_negative_integer(value)) {
        return false;
    }
    const std::uint64_t code = value.integer;
    return code >= static_cast<std::uint64_t>(token_type::kNormal) &&
           code <= static_cast<std::uint64_t>(token_type::kByte);
}

// What the first pass collected. Kept apart from `TokenizerVocabulary` because
// the merge elements are judged against the vocabulary here (OD-10) and handed
// on only inside a validated `BpeMergeTable`, and the added-token count is
// judged here and never handed on at all: on success it is always zero, so
// carrying it would only invite a caller to branch on a number that cannot vary.
//
// Grouped by width, for the same reason `TokenizerVocabulary` is: pairing each
// value with its own presence flag leaves a padding run after every pair, and
// the engine's clang-tidy gate treats excess padding as an error.
struct TokenizerLoad {
    // --- 8-byte members ---
    std::uint64_t added_token_count = 0;
    std::string_view tokenizer_model;
    std::span<const GgufValue> tokens;
    std::span<const GgufValue> scores;
    std::span<const GgufValue> token_types;
    std::span<const GgufValue> merge_elements;

    // --- 4-byte members ---
    std::uint32_t bos_token_id = 0;
    std::uint32_t eos_token_id = 0;
    std::uint32_t unknown_token_id = 0;
    std::uint32_t separator_token_id = 0;
    std::uint32_t padding_token_id = 0;

    // --- 1-byte members ---
    FieldPresence tokenizer_model_presence = FieldPresence::kAbsent;
    FieldPresence tokens_presence = FieldPresence::kAbsent;
    FieldPresence scores_presence = FieldPresence::kAbsent;
    FieldPresence token_types_presence = FieldPresence::kAbsent;
    FieldPresence merge_presence = FieldPresence::kAbsent;
    FieldPresence added_token_presence = FieldPresence::kAbsent;
    FieldPresence bos_token_id_presence = FieldPresence::kAbsent;
    FieldPresence eos_token_id_presence = FieldPresence::kAbsent;
    FieldPresence unknown_token_id_presence = FieldPresence::kAbsent;
    FieldPresence separator_token_id_presence = FieldPresence::kAbsent;
    FieldPresence padding_token_id_presence = FieldPresence::kAbsent;
};

void apply_tokenizer_slot(TokenizerKeySlot slot, const GgufValue& value,
                          TokenizerLoad& load) noexcept {
    switch (slot) {
        case TokenizerKeySlot::kModel: {
            // Borrowed verbatim. Its spelling is not re-checked here: the
            // identifier rule for this key belongs to `extract_model_summary`,
            // and a second copy of it here could only drift from the first.
            if (value.type != GgufValueType::kString) {
                load.tokenizer_model_presence = FieldPresence::kUnexpectedType;
                break;
            }
            load.tokenizer_model = value.text;
            load.tokenizer_model_presence = FieldPresence::kPresent;
            break;
        }
        case TokenizerKeySlot::kTokens:
            load.tokens_presence = take_tokenizer_array(value, ArrayKind::kString, load.tokens);
            break;
        case TokenizerKeySlot::kScores:
            load.scores_presence = take_tokenizer_array(value, ArrayKind::kFloat, load.scores);
            break;
        case TokenizerKeySlot::kTokenType:
            load.token_types_presence =
                take_tokenizer_array(value, ArrayKind::kInteger, load.token_types);
            break;
        // Merges are retained as parsed elements: `load_tokenizer` validates
        // them against the vocabulary (OD-10) and hands the accepted table on.
        // Added tokens are counted rather than retained: the count is judged
        // here and never handed on.
        case TokenizerKeySlot::kMerges:
            load.merge_presence =
                take_tokenizer_array(value, ArrayKind::kString, load.merge_elements);
            break;
        case TokenizerKeySlot::kAddedTokens: {
            std::span<const GgufValue> discarded;
            load.added_token_presence = take_tokenizer_array(value, ArrayKind::kString, discarded);
            load.added_token_count = discarded.size();
            break;
        }
        case TokenizerKeySlot::kBosTokenId:
            load.bos_token_id_presence = take_tokenizer_id(value, load.bos_token_id);
            break;
        case TokenizerKeySlot::kEosTokenId:
            load.eos_token_id_presence = take_tokenizer_id(value, load.eos_token_id);
            break;
        case TokenizerKeySlot::kUnknownTokenId:
            load.unknown_token_id_presence = take_tokenizer_id(value, load.unknown_token_id);
            break;
        case TokenizerKeySlot::kSeparatorTokenId:
            load.separator_token_id_presence =
                take_tokenizer_id(value, load.separator_token_id);
            break;
        case TokenizerKeySlot::kPaddingTokenId:
            load.padding_token_id_presence = take_tokenizer_id(value, load.padding_token_id);
            break;
        case TokenizerKeySlot::kCount:
            break;
    }
}

}  // namespace

TokenizerStatus load_tokenizer(std::span<const GgufMetadataEntry> entries,
                               TokenizerVocabulary& out,
                               BpeMergeTable* out_merges) noexcept {
    // Cleared before any validation: a rejected load empties every output, so
    // a caller can never read a previous model's merge table after a refusal.
    if (out_merges != nullptr) {
        out_merges->clear();
    }
    TokenizerLoad load;
    std::uint64_t seen = 0;
    bool duplicate = false;

    for (const GgufMetadataEntry& entry : entries) {
        for (const TokenizerKeyDescriptor& descriptor : kTokenizerKeys) {
            if (entry.key != descriptor.key) {
                continue;
            }
            const std::uint64_t bit = std::uint64_t{1} << static_cast<unsigned>(descriptor.slot);
            if ((seen & bit) != 0) {
                duplicate = true;
                break;
            }
            seen |= bit;
            apply_tokenizer_slot(descriptor.slot, entry.value, load);
            break;
        }
        if (duplicate) {
            break;
        }
    }

    if (duplicate) {
        out = TokenizerVocabulary{};
        return TokenizerStatus::kDuplicateMetadataKey;
    }

    // A wrong type anywhere in the metadata is refused before anything is judged
    // against the vocabulary, because a span read under the wrong element type is
    // not a span this module may reason about.
    if (load.tokens_presence == FieldPresence::kUnexpectedType ||
        load.scores_presence == FieldPresence::kUnexpectedType ||
        load.token_types_presence == FieldPresence::kUnexpectedType ||
        load.merge_presence == FieldPresence::kUnexpectedType ||
        load.added_token_presence == FieldPresence::kUnexpectedType ||
        load.tokenizer_model_presence == FieldPresence::kUnexpectedType ||
        load.bos_token_id_presence == FieldPresence::kUnexpectedType ||
        load.eos_token_id_presence == FieldPresence::kUnexpectedType ||
        load.unknown_token_id_presence == FieldPresence::kUnexpectedType ||
        load.separator_token_id_presence == FieldPresence::kUnexpectedType ||
        load.padding_token_id_presence == FieldPresence::kUnexpectedType) {
        out = TokenizerVocabulary{};
        return TokenizerStatus::kUnexpectedType;
    }

    // An id that does not fit the format's field is not repaired by narrowing it.
    if (load.bos_token_id_presence == FieldPresence::kInvalidValue ||
        load.eos_token_id_presence == FieldPresence::kInvalidValue ||
        load.unknown_token_id_presence == FieldPresence::kInvalidValue ||
        load.separator_token_id_presence == FieldPresence::kInvalidValue ||
        load.padding_token_id_presence == FieldPresence::kInvalidValue) {
        out = TokenizerVocabulary{};
        return TokenizerStatus::kUnexpectedType;
    }

    // The vocabulary is the whole point of the load: without it there is nothing
    // to hand on, and okaki has no tokenizer of its own to fall back to.
    if (load.tokens_presence != FieldPresence::kPresent || load.tokens.empty()) {
        out = TokenizerVocabulary{};
        return TokenizerStatus::kMissingVocabulary;
    }
    const std::uint64_t vocabulary_size = load.tokens.size();

    // `added_tokens` is refused on its *entries*, not on its presence: those
    // tokens are not recoverable from the embedded vocabulary, whatever the
    // array holds. (`merges` is no longer refused here — the table it declares
    // is judged after the vocabulary and token types it indexes are known.)
    if (load.added_token_presence == FieldPresence::kPresent && load.added_token_count != 0) {
        out = TokenizerVocabulary{};
        return TokenizerStatus::kAddedTokenUnsupported;
    }

    // Both optional arrays are indexed by token id, so a length that differs from
    // the vocabulary's would score or classify the wrong token.
    if (load.scores_presence == FieldPresence::kPresent &&
        load.scores.size() != vocabulary_size) {
        out = TokenizerVocabulary{};
        return TokenizerStatus::kVocabularyLengthMismatch;
    }
    if (load.token_types_presence == FieldPresence::kPresent &&
        load.token_types.size() != vocabulary_size) {
        out = TokenizerVocabulary{};
        return TokenizerStatus::kVocabularyLengthMismatch;
    }
    for (const GgufValue& type : load.token_types) {
        if (!is_known_token_type(type)) {
            out = TokenizerVocabulary{};
            return TokenizerStatus::kUnknownTokenType;
        }
    }

    // Every special token id the file declares must be an index into the
    // vocabulary, including the two the summary owns.
    const std::uint32_t ids[] = {load.bos_token_id, load.eos_token_id, load.unknown_token_id,
                                 load.separator_token_id, load.padding_token_id};
    const FieldPresence presences[] = {load.bos_token_id_presence, load.eos_token_id_presence,
                                       load.unknown_token_id_presence,
                                       load.separator_token_id_presence,
                                       load.padding_token_id_presence};
    for (std::size_t i = 0; i < std::size(ids); ++i) {
        if (presences[i] == FieldPresence::kPresent && ids[i] >= vocabulary_size) {
            out = TokenizerVocabulary{};
            return TokenizerStatus::kSpecialTokenOutOfRange;
        }
    }

    // The merge table is judged last: it indexes the vocabulary and the token
    // types by piece, so it runs only once both are known self-consistent. An
    // absent or empty table is the format's atomic vocabulary and succeeds as
    // an empty table; a declared one must pass OD-10 validation in full.
    // (`out_merges` was cleared at entry, so every early return above already
    // left it empty.)
    if (load.merge_presence == FieldPresence::kPresent && !load.merge_elements.empty()) {
        BpeMergeTable merges;
        const BpeMergeStatus merge_status =
            merges.load(load.merge_elements, load.tokens, load.token_types);
        if (merge_status != BpeMergeStatus::kOk) {
            out = TokenizerVocabulary{};
            return merge_rejection_status(merge_status);
        }
        if (out_merges != nullptr) {
            *out_merges = std::move(merges);
        }
    }

    out.tokenizer_model = load.tokenizer_model;
    out.tokenizer_model_presence = load.tokenizer_model_presence;
    out.tokens = load.tokens;
    out.scores = load.scores;
    out.scores_presence = load.scores_presence;
    out.token_types = load.token_types;
    out.token_types_presence = load.token_types_presence;
    out.unknown_token_id = load.unknown_token_id;
    out.unknown_token_id_presence = load.unknown_token_id_presence;
    out.separator_token_id = load.separator_token_id;
    out.separator_token_id_presence = load.separator_token_id_presence;
    out.padding_token_id = load.padding_token_id;
    out.padding_token_id_presence = load.padding_token_id_presence;
    return TokenizerStatus::kOk;
}

const char* tokenizer_status_name(TokenizerStatus status) noexcept {
    switch (status) {
        case TokenizerStatus::kOk:
            return "ok";
        case TokenizerStatus::kMissingVocabulary:
            return "missing vocabulary";
        case TokenizerStatus::kMergeDependent:
            return "merge-dependent vocabulary";
        case TokenizerStatus::kAddedTokenUnsupported:
            return "unsupported added tokens";
        case TokenizerStatus::kUnexpectedType:
            return "unexpected value type";
        case TokenizerStatus::kVocabularyLengthMismatch:
            return "vocabulary length mismatch";
        case TokenizerStatus::kUnknownTokenType:
            return "unknown token type";
        case TokenizerStatus::kSpecialTokenOutOfRange:
            return "special token out of range";
        case TokenizerStatus::kDuplicateMetadataKey:
            return "duplicate metadata key";
        case TokenizerStatus::kMalformedMergeElement:
            return "malformed merge element";
    }
    return nullptr;
}

const char* tokenizer_status_error_code(TokenizerStatus status) noexcept {
    switch (status) {
        case TokenizerStatus::kOk:
            return nullptr;
        case TokenizerStatus::kMergeDependent:
            // The merge table is well-formed but one okaki refuses to apply
            // (OD-10): a capability judgment on this table, not a bad file.
            return "OKK-TKN-MERGE-DEPENDENT";
        case TokenizerStatus::kAddedTokenUnsupported:
            return "OKK-TKN-UNSUPPORTED";
        case TokenizerStatus::kMissingVocabulary:
        case TokenizerStatus::kUnexpectedType:
        case TokenizerStatus::kVocabularyLengthMismatch:
        case TokenizerStatus::kUnknownTokenType:
        case TokenizerStatus::kSpecialTokenOutOfRange:
        case TokenizerStatus::kDuplicateMetadataKey:
        case TokenizerStatus::kMalformedMergeElement:
            // Structurally fine to read, but the metadata does not describe one
            // self-consistent tokenizer.
            return "OKK-TKN-MALFORMED";
    }
    return nullptr;
}

}  // namespace okaki::loader