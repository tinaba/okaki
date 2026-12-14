// BPE merge table validation and application — see include/okaki/bpe_merges.h
// for the contract and docs/references/gguf-spec.md (observation
// `gguf-spec-merges-element`) for the pinned element form.
#include "okaki/bpe_merges.h"

#include "okaki/tokenizer.h"  // token_type::{kControl, kUnused}

#include <cstddef>
#include <string>
#include <utility>

namespace okaki::loader {
namespace {

// The metadata key the entries overload scans for. One entry of the observation
// `gguf-spec-tokenizer` in docs/references/gguf-spec.md; `tokenizer.cpp` owns
// the same string as part of its key table, and the two are deliberately equal.
constexpr char kMergesKey[] = "tokenizer.ggml.merges";

// The eight value types that carry an integer. The same rule
// `tokenizer.cpp` applies to `token_type` entries, named apart so unity (jumbo)
// batches, which concatenate translation units, stay link-clean.
bool bpe_value_is_integer(GgufValueType type) noexcept {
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

// The octet count of the UTF-8 sequence starting at `piece[i]`. A lead byte
// that cannot start a sequence (a continuation byte, or a code the format
// does not define) yields 1, so malformed or truncated input degrades into
// single-octet units instead of failing: unitising is not validation, and the
// refusal rules for text live in the encode stage (§16 OD-11).
std::size_t bpe_code_point_length(std::string_view piece, std::size_t i) noexcept {
    const std::uint8_t lead = static_cast<std::uint8_t>(piece[i]);
    std::size_t expected;
    if (lead >= 0xC2 && lead <= 0xDF) {
        expected = 2;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
        expected = 3;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
        expected = 4;
    } else {
        return 1;
    }
    if (piece.size() - i < expected) {
        return 1;
    }
    for (std::size_t k = 1; k < expected; ++k) {
        if ((static_cast<std::uint8_t>(piece[i + k]) & 0xC0) != 0x80) {
            return 1;
        }
    }
    return expected;
}

}  // namespace

BpeMergeStatus BpeMergeTable::load(std::span<const GgufValue> merge_elements,
                                   std::span<const GgufValue> tokens,
                                   std::span<const GgufValue> token_types) noexcept {
    clear();

    // The result-type check indexes `token_types` by token id, so a length that
    // differs from the vocabulary's would read the wrong token's type.
    if (!token_types.empty() && token_types.size() != tokens.size()) {
        return BpeMergeStatus::kTokenTypeMismatch;
    }

    // Vocabulary index in first-occurrence order: piece -> (first id, number of
    // entries that equal it). Ordered by byte comparison — the determinism
    // OD-10 requires — and counting duplicates rather than listing them keeps
    // the "exactly one entry" rule decidable without storing every id.
    std::map<std::string_view, std::pair<std::uint32_t, std::uint32_t>> vocab;
    for (std::size_t id = 0; id < tokens.size(); ++id) {
        if (tokens[id].type != GgufValueType::kString) {
            return BpeMergeStatus::kUnexpectedType;
        }
        auto [it, inserted] = vocab.emplace(
            tokens[id].text, std::pair<std::uint32_t, std::uint32_t>{static_cast<std::uint32_t>(id), 1});
        if (!inserted) {
            ++it->second.second;
        }
    }

    // Rules and ranks are built locally and committed only when every element
    // passes, so a rejected load never leaves the rules of a valid prefix
    // behind — the table is empty after any rejection, as its contract says.
    std::vector<BpeMergePair> rules;
    std::map<std::pair<std::string_view, std::string_view>, std::uint32_t> ranks;
    rules.reserve(merge_elements.size());
    for (const GgufValue& element : merge_elements) {
        // Shape is judged before semantics, element by element in array order:
        // the first malformation ends the load, so a rejected table is never
        // reported by whichever check happens to run second.
        if (element.type != GgufValueType::kString) {
            return BpeMergeStatus::kUnexpectedType;
        }
        const std::string_view text = element.text;
        if (text.empty()) {
            return BpeMergeStatus::kEmptyElement;
        }
        const std::size_t separator = text.find(' ');
        if (separator == std::string_view::npos) {
            return BpeMergeStatus::kMissingSeparator;
        }
        // A second 0x20 is a shape malformation even when both halves happen
        // to resolve: the pinned invariant is that a piece contains no 0x20
        // (a space inside a piece is written as the replacement character),
        // so an element with two separators is not a merge the pinned encoding
        // describes. Refused rather than re-split or guessed.
        if (text.find(' ', separator + 1) != std::string_view::npos) {
            return BpeMergeStatus::kMultipleSeparators;
        }
        // Split at the first 0x20, byte for byte: no unescaping, no trimming,
        // no other normalisation.
        const BpeMergePair pair{text.substr(0, separator), text.substr(separator + 1)};
        if (pair.left.empty() || pair.right.empty()) {
            return BpeMergeStatus::kEmptyPiece;
        }

        // Both pieces must resolve to exactly one vocabulary entry (OD-10
        // okaki policy): zero means the piece is outside the vocabulary,
        // several means the vocabulary repeats it, and neither has an answer.
        const auto left_entry = vocab.find(pair.left);
        if (left_entry == vocab.end() || left_entry->second.second != 1) {
            return BpeMergeStatus::kUnresolvablePiece;
        }
        const auto right_entry = vocab.find(pair.right);
        if (right_entry == vocab.end() || right_entry->second.second != 1) {
            return BpeMergeStatus::kUnresolvablePiece;
        }

        // The same ordered pair at two ranks would make the array order —
        // precedence, the whole meaning of it — ambiguous.
        if (!ranks
                 .emplace(std::pair<std::string_view, std::string_view>{pair.left, pair.right},
                          static_cast<std::uint32_t>(rules.size()))
                 .second) {
            return BpeMergeStatus::kDuplicatePair;
        }

        // Result-type check (OD-10 okaki policy). The result is the two pieces
        // concatenated; the halves of an element are not contiguous — one
        // separator byte sits between them — so the result is materialised
        // once, here, bounded by the element size the reader already capped.
        std::string result;
        result.reserve(pair.left.size() + pair.right.size());
        result.append(pair.left);
        result.append(pair.right);
        const auto result_entry = vocab.find(result);
        if (result_entry != vocab.end()) {
            if (result_entry->second.second != 1) {
                // The merge names a result the vocabulary repeats, so the one
                // entry whose type would be checked has no answer.
                return BpeMergeStatus::kUnresolvablePiece;
            }
            if (!token_types.empty()) {
                const GgufValue& type = token_types[result_entry->second.first];
                if (!bpe_value_is_integer(type.type)) {
                    return BpeMergeStatus::kTokenTypeMismatch;
                }
                const std::int32_t code = static_cast<std::int32_t>(type.integer);
                if (code == token_type::kControl || code == token_type::kUnused) {
                    return BpeMergeStatus::kReservedResultType;
                }
            }
        }
        // A result outside the vocabulary is *not* a refusal: a merge may
        // produce an intermediate string the final vocabulary never promoted
        // to a token. Such a residual piece fails the encode with no
        // byte-split fallback (§16 OD-10) — an encode-stage rule, not a load
        // one — and with `token_types` absent there is no type to consult.
        rules.push_back(pair);
    }
    rules_ = std::move(rules);
    rank_ = std::move(ranks);
    return BpeMergeStatus::kOk;
}

BpeMergeStatus BpeMergeTable::load(std::span<const GgufMetadataEntry> entries,
                                   std::span<const GgufValue> tokens,
                                   std::span<const GgufValue> token_types) noexcept {
    const GgufValue* merges = nullptr;
    for (const GgufMetadataEntry& entry : entries) {
        if (entry.key != kMergesKey) {
            continue;
        }
        if (merges != nullptr) {
            clear();
            return BpeMergeStatus::kDuplicateMetadataKey;
        }
        merges = &entry.value;
    }
    if (merges == nullptr) {
        // The format's own meaning of an absent table: the tokens are atomic.
        clear();
        return BpeMergeStatus::kOk;
    }
    // The declared element type is judged even for an empty array: the reader
    // keeps the declaration, so an empty array of the wrong element type is
    // still a wrongly typed `tokenizer.ggml.merges`, not an atomic vocabulary.
    if (merges->type != GgufValueType::kArray || merges->element_type != GgufValueType::kString) {
        clear();
        return BpeMergeStatus::kUnexpectedType;
    }
    return load(merges->elements, tokens, token_types);
}

void BpeMergeTable::apply(std::string_view piece,
                          std::vector<std::string_view>& out) const noexcept {
    out.clear();
    if (piece.empty()) {
        return;
    }

    // Initial partition: the piece's individual UTF-8 code points, in order.
    std::size_t i = 0;
    while (i < piece.size()) {
        const std::size_t length = bpe_code_point_length(piece, i);
        out.push_back(piece.substr(i, length));
        i += length;
    }

    // The pinned fixpoint (observation `gguf-spec-merges-element`): repeatedly
    // merge every occurrence of the lowest-rank applicable adjacent pair until
    // no rule fires. Merging a pair concatenates its two units, so every unit
    // — initial or merged — is a contiguous view into `piece`, and the
    // partition always tiles the same bytes: application never changes what
    // the piece says, only how it is cut.
    const std::uint32_t rule_count = static_cast<std::uint32_t>(rules_.size());
    while (true) {
        std::uint32_t best = rule_count;
        for (std::size_t j = 0; j + 1 < out.size(); ++j) {
            const auto it = rank_.find({out[j], out[j + 1]});
            if (it != rank_.end() && it->second < best) {
                best = it->second;
            }
        }
        if (best == rule_count) {
            break;  // no rule fires: the partition is the fixpoint
        }
        const BpeMergePair rule = rules_[best];
        // Left-to-right, non-overlapping: after a merge the pair starting at
        // the consumed unit's position is judged in the next fixpoint round,
        // at its own rank — never inside this pass.
        for (std::size_t j = 0; j + 1 < out.size(); ++j) {
            if (out[j] == rule.left && out[j + 1] == rule.right) {
                out[j] = std::string_view(out[j].data(), out[j].size() + out[j + 1].size());
                out.erase(out.begin() + static_cast<std::ptrdiff_t>(j) + 1);
            }
        }
    }
}

const char* bpe_merge_status_name(BpeMergeStatus status) noexcept {
    switch (status) {
        case BpeMergeStatus::kOk:
            return "ok";
        case BpeMergeStatus::kUnexpectedType:
            return "unexpected merge element type";
        case BpeMergeStatus::kEmptyElement:
            return "empty merge element";
        case BpeMergeStatus::kMissingSeparator:
            return "merge element missing separator";
        case BpeMergeStatus::kMultipleSeparators:
            return "merge element has multiple separators";
        case BpeMergeStatus::kEmptyPiece:
            return "empty merge piece";
        case BpeMergeStatus::kTokenTypeMismatch:
            return "token type mismatch";
        case BpeMergeStatus::kDuplicateMetadataKey:
            return "duplicate metadata key";
        case BpeMergeStatus::kUnresolvablePiece:
            return "unresolvable merge piece";
        case BpeMergeStatus::kDuplicatePair:
            return "duplicate merge pair";
        case BpeMergeStatus::kReservedResultType:
            return "reserved merge result type";
    }
    return nullptr;
}

const char* bpe_merge_status_error_code(BpeMergeStatus status) noexcept {
    switch (status) {
        case BpeMergeStatus::kOk:
            return nullptr;
        case BpeMergeStatus::kUnexpectedType:
        case BpeMergeStatus::kEmptyElement:
        case BpeMergeStatus::kMissingSeparator:
        case BpeMergeStatus::kMultipleSeparators:
        case BpeMergeStatus::kEmptyPiece:
        case BpeMergeStatus::kTokenTypeMismatch:
        case BpeMergeStatus::kDuplicateMetadataKey:
            // The element or the block does not have a shape the pinned form
            // describes: a bad file, discarded and re-acquired, never repaired.
            return "OKK-TKN-MALFORMED";
        case BpeMergeStatus::kUnresolvablePiece:
        case BpeMergeStatus::kDuplicatePair:
        case BpeMergeStatus::kReservedResultType:
            // Well-formed elements, but a table okaki will not apply: the
            // merge table the model needs is not the one the file carries.
            return "OKK-TKN-MERGE-DEPENDENT";
    }
    return nullptr;
}

}  // namespace okaki::loader