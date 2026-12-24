// BPE encode/decode over a validated vocabulary and merge table
// (issue #160, REF-008, design §7.3 and §16 OD-10).
//
// `load_tokenizer` validates the vocabulary and `BpeMergeTable` validates and
// applies the merges; this module is the surface that joins them. It is the
// first code that turns text into token ids, so it follows the same rule as
// the loader: never approximate. A residual piece with no vocabulary entry
// fails the encode — there is no byte-split fallback (OD-10) — and decode
// refuses an id outside the vocabulary instead of skipping it.
//
// Pre-tokenization is the bounded subset stated here: maximal runs of ASCII
// whitespace and maximal runs of non-whitespace, tiling the input exactly.
// Merges never cross a piece boundary (OD-10). The full GPT-2-style regex
// subset is the remaining #37 pre-tokenizer slice; nothing here claims to
// reproduce it, and the partition is exact by construction, so decode is
// always the inverse of encode for every accepted input.
#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "okaki/bpe_merges.h"
#include "okaki/gguf_reader.h"  // GgufValue

namespace okaki::loader {

enum class EncodeStatus : std::uint8_t {
    kOk = 0,
    // `init` has not succeeded; encode/decode refuse rather than guess.
    kNotInitialised,
    // A token entry is not a string; the vocabulary does not line up.
    kNonStringToken,
    // The vocabulary repeats a string, so a residual has no single id.
    kDuplicateVocabularyEntry,
    // After the merge fixpoint a residual piece has no vocabulary entry.
    kResidualUnresolvable,
    // A decode id is not an index into the vocabulary.
    kTokenOutOfRange,
};

const char* encode_status_name(EncodeStatus status) noexcept;

// Registry code for `status`, or `nullptr` for `kOk`. Only existing codes
// are used (#160 adds none): a vocabulary that does not line up with its
// merges is the `OKK-TKN-MALFORMED` group.
const char* encode_status_error_code(EncodeStatus status) noexcept;

// Encode/decode over borrowed vocabulary views. `tokens` and `merges` must
// outlive the encoder; the encoder owns only its lookup index.
class BpeEncoder {
public:
    // Builds the token-string -> id index from `tokens` (indexed by token
    // id). On any refusal the encoder is left uninitialised and encode/decode
    // keep refusing.
    EncodeStatus init(std::span<const GgufValue> tokens) noexcept;

    // Encodes `text` into token ids. `out` is overwritten on success and
    // cleared on refusal. Pure function of the input bytes and the loaded
    // table: no hash-order, locale, or clock dependence.
    EncodeStatus encode(std::string_view text, const BpeMergeTable& merges,
                        std::vector<std::uint32_t>& out) const noexcept;

    // Decodes ids back to text by concatenating the vocabulary strings.
    // `out` is overwritten on success and cleared on refusal.
    EncodeStatus decode(std::span<const std::uint32_t> ids, std::string& out) const noexcept;

    bool initialised() const noexcept { return initialised_; }

private:
    std::vector<std::string_view> tokens_;
    std::map<std::string_view, std::uint32_t> index_;
    bool initialised_ = false;
};

}  // namespace okaki::loader
