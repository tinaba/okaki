// Tokenizer vocabulary load (PR-025b/025c, REF-008 and RT-MOD-006/011,
// design §7.3).
//
// Turns an already-parsed metadata block into the embedded vocabulary the engine
// loads a model with. This decides whether the file describes a vocabulary okaki
// can reproduce exactly, and refuses the file when it does not — including a
// `tokenizer.ggml.merges` table the vocabulary is only defined once applied,
// which since OD-10 (design §16) is validated and retained as a `BpeMergeTable`
// rather than refused outright. It does not tokenize anything: the
// pre-tokenizer and the encode/decode surfaces follow this load.
//
// The rule that governs every check here is the same one the chat-template gate
// follows: **never approximate a tokenizer**. A BPE vocabulary read without its
// merge table is not a slightly worse tokenizer, it is a different one — every
// merge pair is silently dropped, words split into fragments, and the model's
// output degrades with no error anywhere. So a file whose vocabulary depends on
// `tokenizer.ggml.merges` is read only when the table is present and OD-10
// validates it exactly, and is refused when it is not.
//
// `tokenizer.ggml.model` is reported verbatim and never pinned, for the reason
// `okaki/gguf_metadata.h` records: a family allowlist would refuse a valid new
// model the moment the ecosystem adds one. What this module refuses is what the
// metadata actually *declares* — merges, added tokens, a vocabulary that does not
// line up with itself — so an unlisted family is refused by a missing capability
// rather than by a forgotten allowlist entry.
//
// The load itself allocates nothing and reads nothing: every view borrows the
// input buffer and the caller's `GgufValueStore`, which must outlive the result.
// A validated merge table is the one retained product, and it borrows those same
// buffers (`okaki/bpe_merges.h`).
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "okaki/bpe_merges.h"
#include "okaki/gguf_metadata.h"  // FieldPresence
#include "okaki/gguf_reader.h"

namespace okaki::loader {

// What became of the tokenizer load. Append-only: new reasons take the next
// number, and an existing number never changes meaning.
//
// The first four are refusals with distinct operational meaning (see
// `docs/runbooks/tokenizer-rejected.md`); the rest all say the file's tokenizer
// metadata does not line up with itself.
enum class TokenizerStatus : std::uint8_t {
    kOk = 0,
    // No `tokenizer.ggml.tokens`, or a vocabulary with no entries. Okaki has no
    // tokenizer of its own to fall back on, so there is nothing to load.
    kMissingVocabulary,
    // `tokenizer.ggml.merges` is present and well-formed, but the table it
    // declares is one okaki refuses to apply: a piece that does not resolve to
    // exactly one vocabulary entry, the same pair at two ranks, or a merge
    // result whose type is reserved (OD-10, design §16). The number keeps its
    // registry mapping even though the meaning has narrowed from "merges
    // present" to "merge table refused" (#157 Q2).
    kMergeDependent,
    // `tokenizer.ggml.added_tokens` declares at least one token added after
    // training. Those tokens are not recoverable from the embedded vocabulary.
    kAddedTokenUnsupported,
    // A key this module reads is present under a value type it refuses, or an
    // array declares an element type the format does not allow for that key.
    kUnexpectedType,
    // `scores` or `token_type` is present but its length differs from the
    // vocabulary, so it would be indexed by the wrong token.
    kVocabularyLengthMismatch,
    // A `token_type` entry is outside the set the format defines (1..6).
    kUnknownTokenType,
    // A special token id is present but is not an index into the vocabulary.
    kSpecialTokenOutOfRange,
    // One of the keys this module reads appears more than once.
    kDuplicateMetadataKey,
    // A `tokenizer.ggml.merges` element lacks the string shape the pinned
    // observation describes: not a string, empty, without the 0x20 separator,
    // or with an empty piece on either side of the separator. A bad file,
    // discarded and re-acquired, never repaired.
    kMalformedMergeElement,
};

// The embedded vocabulary, as far as this load goes. Every borrowed view points
// into the input buffer the reader parsed, so `entries` and the caller's
// `GgufValueStore` must outlive it.
//
// Fields are grouped by width — the borrowed views, then the scalars, then the
// one-byte presence flags — for the reason `GgufModelSummary` records: pairing a
// value with its own presence leaves a padding run in every pair, and the
// engine's clang-tidy gate treats excess padding as an error.
struct TokenizerVocabulary {
    // --- borrowed views (16 bytes each) ---

    // `tokenizer.ggml.model`, verbatim: the embedded-vocabulary tokenizer family
    // (`llama`, `replit`, `gpt2`, `rwkv`, or a name the reference does not
    // enumerate). Reported, never pinned. This module does not re-validate its
    // spelling; `extract_model_summary` owns that rule and refuses a value
    // outside its declared identifier shape, so registration runs both.
    std::string_view tokenizer_model;

    // `tokenizer.ggml.tokens`, indexed by token id. Non-empty on success, and
    // every element is a string.
    std::span<const GgufValue> tokens;

    // `tokenizer.ggml.scores`, indexed by token id, empty when the file omits the
    // key. The format says a scoreless vocabulary means every token is equally
    // likely; okaki does not act on that, so an empty span simply means absent.
    std::span<const GgufValue> scores;

    // `tokenizer.ggml.token_type`, indexed by token id, empty when the file
    // omits the key. Every element is one of `token_type::kNormal` ..
    // `token_type::kByte`.
    std::span<const GgufValue> token_types;

    // --- scalars (4 bytes each) ---

    // `tokenizer.ggml.unknown_token_id`, `tokenizer.ggml.separator_token_id` and
    // `tokenizer.ggml.padding_token_id`. Each is a valid index into `tokens` when
    // present; when absent it stays 0 and its presence flag says so, because 0 is
    // also a real token id.
    //
    // `bos_token_id` and `eos_token_id` are deliberately *not* repeated here:
    // `GgufModelSummary` already owns them, and two sources of truth for one id
    // would drift. Registration loads both summaries, so the tokenization layer
    // has all five from the two structs.
    std::uint32_t unknown_token_id = 0;
    std::uint32_t separator_token_id = 0;
    std::uint32_t padding_token_id = 0;

    // --- presence of each field above ---

    FieldPresence tokenizer_model_presence = FieldPresence::kAbsent;
    FieldPresence scores_presence = FieldPresence::kAbsent;
    FieldPresence token_types_presence = FieldPresence::kAbsent;
    FieldPresence unknown_token_id_presence = FieldPresence::kAbsent;
    FieldPresence separator_token_id_presence = FieldPresence::kAbsent;
    FieldPresence padding_token_id_presence = FieldPresence::kAbsent;
};

// The token types the format defines, as the `tokenizer.ggml.token_type` codes.
// The set is closed: the format enumerates exactly these, so an entry outside it
// is refused rather than read as normal. (Unlike the *family* and the file type,
// which are open sets the reference says may grow.)
namespace token_type {
constexpr std::int32_t kNormal = 1;
constexpr std::int32_t kUnknown = 2;
constexpr std::int32_t kControl = 3;
constexpr std::int32_t kUserDefined = 4;
constexpr std::int32_t kUnused = 5;
constexpr std::int32_t kByte = 6;
}  // namespace token_type

// Loads the embedded vocabulary from an already-parsed metadata block.
//
// `out` is overwritten in full either way, so a rejected call leaves an empty,
// consistent vocabulary behind rather than a partially updated one.
//
// `out_merges`, when non-null, receives the validated merge table: on success it
// holds the file's `tokenizer.ggml.merges` (cleared when the file omits the key
// or declares it empty, which the format defines as the atomic vocabulary), and
// on rejection it is cleared. The table borrows the same buffer and
// `GgufValueStore` the vocabulary does, so those must outlive it.
//
// Both a merge-free and an added-token-free file with a self-consistent
// vocabulary succeed, whatever `tokenizer.ggml.model` says. A non-empty merge
// table succeeds when OD-10 validation accepts it, and reports
// `kMalformedMergeElement` or `kMergeDependent` when it does not. Absence of
// `scores` or `token_type` succeeds; both, when present, must be exactly as long
// as the vocabulary.
TokenizerStatus load_tokenizer(std::span<const GgufMetadataEntry> entries,
                               TokenizerVocabulary& out,
                               BpeMergeTable* out_merges = nullptr) noexcept;

// A stable, log-safe name for `status`, or `nullptr` for an unrecognised value.
const char* tokenizer_status_name(TokenizerStatus status) noexcept;

// The registry code the caller should report for `status`, or `nullptr` for
// `kOk`. Kept next to the status rather than in the caller so that a new status
// cannot be added without deciding its code.
const char* tokenizer_status_error_code(TokenizerStatus status) noexcept;

}  // namespace okaki::loader