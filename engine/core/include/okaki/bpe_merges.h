// BPE merge table validation and application (PR-025c, REF-008 and
// RT-MOD-006/011, design §7.3 and §16 OD-10).
//
// Validates and applies the `tokenizer.ggml.merges` table pinned by the
// observation `gguf-spec-merges-element` in docs/references/gguf-spec.md: each
// element is two pieces exactly as they appear in `tokenizer.ggml.tokens`,
// joined by exactly one ASCII space (0x20); the first 0x20 is the separator and
// no escaping, unescaping, trimming, or other normalisation is performed. Array
// order is merge precedence — index 0 is the highest precedence. The whole
// table is validated at load and refused fail-closed: a table okaki cannot
// apply exactly is never loaded, mirroring the no-approximation rule the
// tokenizer load follows.
//
// This module does not tokenize. `BpeMergeTable::apply` reduces a single
// pre-tokenised piece to its fixpoint partition; splitting text into
// pre-tokenised pieces is the encode stage's job (§16 OD-11 pre-tokenizer
// subset), and merges never cross a piece boundary.
//
// Determinism (OD-10): every index here is an ordered `std::map` keyed by file
// bytes; there is no hash-order, locale, or clock dependence anywhere, so a
// validated table applies identically on every run.
#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "okaki/gguf_reader.h"  // GgufMetadataEntry, GgufValue

namespace okaki::loader {

// One validated `tokenizer.ggml.merges` element: the two pieces the element
// joins, in precedence order. Both views borrow the input buffer the reader
// parsed, so that buffer (and the caller's `GgufValueStore`, when the pieces
// came from parsed arrays) must outlive the table.
struct BpeMergePair {
    std::string_view left;
    std::string_view right;
};

// What became of a merge-table load. The numbers are internal — what callers
// see is the registry code from `bpe_merge_status_error_code`, never the raw
// value — so a reason may join either group without breaking a contract.
//
// The first group after `kOk` are *shape* malformations — the element does not
// have the pinned string form at all — and map to `OKK-TKN-MALFORMED`; the
// second group are *semantic* refusals, where every element is well-formed but
// the table as a whole is one okaki will not apply, and map to
// `OKK-TKN-MERGE-DEPENDENT`.
enum class BpeMergeStatus : std::uint8_t {
    kOk = 0,
    // --- element-shape malformations (OKK-TKN-MALFORMED) ---

    // An element is not a string. Unreachable through `load_tokenizer`, which
    // checks element types before this runs, but judged here as well so a
    // standalone caller cannot feed a wrongly typed array in.
    kUnexpectedType,
    // A zero-length element: it carries neither piece nor separator.
    kEmptyElement,
    // An element without any 0x20: the pinned form joins the two pieces with
    // exactly one space, so an element with no separator does not describe a
    // merge.
    kMissingSeparator,
    // An element with more than one 0x20. The pinned invariant is that a
    // piece contains no 0x20 (a space inside a piece is written as the
    // replacement character), so an element with a second separator is not a
    // merge the pinned encoding describes — even when both halves happen to
    // resolve to vocabulary entries. Refused, not re-split.
    kMultipleSeparators,
    // An element whose split at the first 0x20 leaves an empty piece on either
    // side: a leading separator (" h"), a trailing one ("h "), or a lone one
    // (" "). The merge must name two pieces, and neither side may be empty.
    kEmptyPiece,
    // `token_types` is neither empty nor exactly as long as `tokens`, or an
    // entry the result check needs to read is not an integer. Unreachable
    // through `load_tokenizer`, which judges both first; a defensive refusal
    // so a standalone caller cannot index a type by the wrong token.
    kTokenTypeMismatch,
    // `tokenizer.ggml.merges` appears more than once in the metadata block the
    // entries overload scans. Reachable only through that convenience overload:
    // `load_tokenizer` judges duplicate keys itself before anything here runs.
    kDuplicateMetadataKey,
    // --- semantic refusals (OKK-TKN-MERGE-DEPENDENT) ---

    // An element piece does not resolve to exactly one `tokenizer.ggml.tokens`
    // entry — zero entries (the piece is outside the vocabulary) or several
    // (the vocabulary repeats it, so "exactly one" has no answer). The same
    // rule applies to a merge *result* that resolves to several entries: it
    // names the token the merge produces, and its type has no single answer.
    // OD-10 refuses the table rather than repairing it.
    kUnresolvablePiece,
    // The same ordered pair appears at two ranks. Which precedence the pair
    // would carry is ambiguous, and precedence is the whole meaning of the
    // array order.
    kDuplicatePair,
    // A merge result — the concatenation `left` + `right` — resolves to a
    // vocabulary entry whose `tokenizer.ggml.token_type` is `control` or
    // `unused`. OD-10 refuses the table at load instead of emitting a
    // reserved-type token. A result *outside* the vocabulary is not one: a
    // merge may produce an intermediate string the final vocabulary never
    // promoted to a token, and such a residual piece is refused at encode,
    // not at load.
    kReservedResultType,
};

// A stable, log-safe name for `status`, or `nullptr` for an unrecognised value.
const char* bpe_merge_status_name(BpeMergeStatus status) noexcept;

// The registry code `status` reports, or `nullptr` for `kOk`. Kept next to the
// status so a new status cannot be added without deciding its code.
const char* bpe_merge_status_error_code(BpeMergeStatus status) noexcept;

// A validated `tokenizer.ggml.merges` table, ready to apply. The table borrows
// the input buffer and the caller's `GgufValueStore` through every view it
// holds, so those must outlive it; the table owns only its own index, which it
// builds at load and never mutates afterwards.
class BpeMergeTable {
public:
    // Validates and loads `merge_elements` — the parsed elements of
    // `tokenizer.ggml.merges` — against `tokens` (`tokenizer.ggml.tokens`,
    // indexed by token id) and `token_types` (`tokenizer.ggml.token_type`,
    // empty when the file omits the key, in which case the result-type check
    // has nothing to consult and passes vacuously).
    //
    // Validation is fail-fast in array order: the first malformation or
    // refusal is reported and the table is left empty, so a rejected load never
    // leaves a partially applied table behind.
    BpeMergeStatus load(std::span<const GgufValue> merge_elements,
                        std::span<const GgufValue> tokens,
                        std::span<const GgufValue> token_types) noexcept;

    // Convenience for a standalone caller: finds `tokenizer.ggml.merges` in an
    // already-parsed metadata block and loads it. A duplicated key is refused
    // (`kDuplicateMetadataKey`); an absent key succeeds with an empty table,
    // which is the format's own meaning of "the tokens are atomic".
    BpeMergeStatus load(std::span<const GgufMetadataEntry> entries,
                        std::span<const GgufValue> tokens,
                        std::span<const GgufValue> token_types) noexcept;

    // Applies the validated table to one pre-tokenised piece and writes the
    // fixpoint partition to `out` (which is overwritten, and whose views all
    // point into `piece`, so `piece` must outlive the result).
    //
    // The piece enters merge application as its individual UTF-8 code points —
    // the unitisation the observation's canonical GPT-2 encoder works in, and
    // the only unitisation expressible with vocabulary strings, since a piece
    // never contains 0x20 and every pair compares against substring views of
    // the piece. Malformed or truncated UTF-8 contributes single-octet units
    // rather than failing here: the piece comes from the caller's
    // pre-tokeniser, and refusing text is the encode stage's rule (OD-11, no
    // byte-split fallback), not this module's.
    //
    // The application is the pinned algorithm: repeatedly find the
    // lowest-rank applicable adjacent pair in the current partition and merge
    // all of its occurrences, until no rule fires. An empty piece partitions to
    // nothing; a table with no rules leaves the piece as its initial partition.
    void apply(std::string_view piece, std::vector<std::string_view>& out) const noexcept;

    // True when the table declares no merge rules — the format's atomic
    // vocabulary, whether the file omitted `merges` or declared it empty.
    bool empty() const noexcept { return rules_.empty(); }

    // The validated rules in precedence order: index 0 is the highest
    // precedence. Exposed for the encode stage and for tests, not for a second
    // validation pass.
    std::span<const BpeMergePair> rules() const noexcept { return rules_; }

    // Drops every rule and rank. A cleared table applies nothing and stays
    // valid, so a caller can reuse one across loads.
    void clear() noexcept {
        rules_.clear();
        rank_.clear();
    }

private:
    std::vector<BpeMergePair> rules_;
    std::map<std::pair<std::string_view, std::string_view>, std::uint32_t> rank_;
};

}  // namespace okaki::loader