// GGUF metadata extraction (PR-024a, RT-ADM-002, design §3.2 module `loader`).
//
// Turns an already-parsed metadata KV block into the typed summary the engine
// reports to the control plane (design §3.2, OD-7): architecture identity, the
// quantization fields, tokenizer identity, and the raw chat template. This
// module does not parse bytes — `okaki/gguf_reader.h` owns the bounded parse and
// this file only classifies what it produced.
//
// Two rules govern every field:
//
//   * **Reported, never defaulted.** A key the file does not carry stays
//     `kAbsent` with its zero value. Whether an absent field is acceptable is a
//     registration decision (PR-024b/PR-026c), not something this module
//     silently fills in.
//   * **One owner for the key namespace.** The key strings and the value shapes
//     accepted here are recorded as the observation `gguf-spec-metadata-keys` in
//     `docs/references/gguf-spec.md`. That record — not this file — is the review
//     gate when the format changes (REF-002/REF-003/REF-004).
//
// Membership is deliberately *not* pinned where the format leaves a set open.
// `tokenizer.ggml.model` and `general.file_type` are reported with their raw
// value even for a name or code the reference does not enumerate, because a
// pinned allowlist would reject a valid new model the moment the ecosystem adds
// one. The same reasoning OD-8 records for tensor type codes applies here, with
// the opposite conclusion: a *removed* identifier is refused, an unlisted one is
// not. No removed member of either set is refused today, because no decision
// record says to; that gap is recorded on the observation, not papered over here.
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "okaki/gguf_reader.h"

namespace okaki::loader {

// Upper bound on the identifier fields: `general.architecture` and
// `tokenizer.ggml.model`. The format bounds a *key* at 65535 bytes, but these
// are machine identifiers that okaki uses as map keys and prints in diagnostics,
// so they get a much smaller bound of their own. A value past this is
// `kInvalidValue`, never a truncation.
//
// Both fields must also be non-empty and spelled with letters, digits and the
// separators `.` `_` `-`; anything else is `kInvalidValue`. Case is not part of
// the rule: the value is reported verbatim, so an allowlist of known families or
// a case restriction would only refuse writers the reference does not enumerate.
constexpr std::uint64_t kMaxIdentifierBytes = 64;

// What became of one field of the summary.
enum class FieldPresence : std::uint8_t {
    kAbsent = 0,        // the key is not in the file; the field keeps its default
    kPresent,           // present under an accepted type and inside its declared shape
    kUnexpectedType,    // present, but under a value type this extraction refuses
    kInvalidValue,      // present under an accepted type, but outside its declared shape
};

// The typed summary of one model file. Every borrowed view points into the
// input buffer the reader parsed, so `entries` and the caller's `GgufValueStore`
// must outlive it.
//
// Fields are grouped by width — the borrowed views, then the counts, then the
// 32-bit scalars, then the one-byte presence flags — rather than pairing each
// value with its own presence. Pairing leaves a padding run inside every pair,
// and the engine's clang-tidy gate treats excess padding as an error
// (`performance.*`); grouping removes all internal padding, and the per-field
// comments below still record which GGUF key each field reports.
struct GgufModelSummary {
    // --- borrowed views (16 bytes each) ---

    // `general.architecture`: the model's architecture identifier.
    std::string_view architecture;

    // `tokenizer.ggml.model`: the embedded-vocabulary tokenizer family.
    std::string_view tokenizer_model;

    // `tokenizer.chat_template`, verbatim. Hashing and subset validation belong
    // to PR-026c; nothing here normalises or rewrites the template, so the
    // digest taken later is over exactly the bytes the model declared.
    std::string_view chat_template;

    // --- counts (8 bytes each) ---

    // Element count of `tokenizer.ggml.tokens`, which is the vocabulary size.
    // The strings themselves are left to the tokenizer load (PR-025b).
    std::uint64_t vocabulary_size = 0;

    // Element count of `tokenizer.ggml.merges`. Absent means the vocabulary is
    // treated as atomic, which is a fact the tokenizer needs and so is reported.
    std::uint64_t merge_count = 0;

    // --- scalars (4 bytes) ---

    // `general.quantization_version`: the quantization format version. Absent in
    // an unquantized file; reported raw, never interpreted here.
    std::uint32_t quantization_version = 0;

    // `general.file_type`: the enumerated type of the majority of the tensors.
    // Optional, and inferred elsewhere; reported raw here.
    std::uint32_t file_type = 0;

    // `tokenizer.ggml.bos_token_id` and `tokenizer.ggml.eos_token_id`.
    std::uint32_t bos_token_id = 0;
    std::uint32_t eos_token_id = 0;

    // --- presence of each field above ---

    FieldPresence architecture_presence = FieldPresence::kAbsent;
    FieldPresence tokenizer_model_presence = FieldPresence::kAbsent;
    FieldPresence chat_template_presence = FieldPresence::kAbsent;
    FieldPresence vocabulary_size_presence = FieldPresence::kAbsent;
    FieldPresence merge_count_presence = FieldPresence::kAbsent;
    FieldPresence quantization_version_presence = FieldPresence::kAbsent;
    FieldPresence file_type_presence = FieldPresence::kAbsent;
    FieldPresence bos_token_id_presence = FieldPresence::kAbsent;
    FieldPresence eos_token_id_presence = FieldPresence::kAbsent;
};

// Extracts `GgufModelSummary` from an already-parsed metadata block.
//
// Allocates nothing and reads nothing: it only classifies `entries`.
//
// The single failure is an ambiguous input — the same key okaki extracts appearing
// more than once, reported as `kDuplicateMetadataKey`. Ambiguity in a key this
// extraction does not read is not its concern; structural and semantic lint of
// the whole KV block stays out of the loader's bounded parse (see
// `okaki/gguf_reader.h`). A key this extraction *does* read appearing twice would
// otherwise mean silently preferring whichever occurrence came first.
//
// `out` is overwritten in full, so a failed call leaves a consistent summary
// behind rather than a partially updated one.
GgufStatus extract_model_summary(std::span<const GgufMetadataEntry> entries,
                                 GgufModelSummary& out) noexcept;

}  // namespace okaki::loader