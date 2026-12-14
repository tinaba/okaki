// Tokenizer vocabulary load tests (PR-025b, RT-MOD-006/011): the load must accept
// a merge-free, self-consistent vocabulary whatever the family says, and refuse
// everything it cannot reproduce exactly. The key names and value shapes come
// from the observation `gguf-spec-metadata-keys` in
// docs/references/gguf-spec.md; the fixtures here are hand-built byte sequences.
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/gguf_reader.h"
#include "okaki/tokenizer.h"

using okaki::loader::kGgufMagic;
using okaki::loader::kSupportedGgufVersion;
using okaki::loader::limits_for_file_size;
using okaki::loader::load_tokenizer;
using okaki::loader::parse_gguf_header;
using okaki::loader::parse_metadata_block;
using okaki::loader::tokenizer_status_error_code;
using okaki::loader::tokenizer_status_name;
using okaki::loader::BoundedCursor;
using okaki::loader::FieldPresence;
using okaki::loader::GgufHeader;
using okaki::loader::GgufMetadataEntry;
using okaki::loader::GgufStatus;
using okaki::loader::GgufValueStore;
using okaki::loader::GgufValueType;
using okaki::loader::TokenizerStatus;
using okaki::loader::TokenizerVocabulary;

namespace {

// A namespace cannot be pulled in with a using-declaration, so it gets an alias.
namespace token_type = okaki::loader::token_type;

using bytes = std::vector<std::uint8_t>;

constexpr GgufValueType kString = GgufValueType::kString;

// Minimal hand-built GGUF writer. Nothing here is shared with production code.
class Fixture {
public:
    void u32(std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    }
    void u64(std::uint64_t value) {
        for (int shift = 0; shift < 64; shift += 8) {
            bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    }
    void string(std::string_view value) {
        u64(value.size());
        for (const char c : value) {
            bytes_.push_back(static_cast<std::uint8_t>(c));
        }
    }
    void key_value(std::string_view key, GgufValueType type) {
        string(key);
        u32(static_cast<std::uint32_t>(type));
    }
    // Array body: element type plus the element count. The array's own value
    // type header belongs to the caller.
    void array(GgufValueType element_type, std::uint64_t count) {
        u32(static_cast<std::uint32_t>(element_type));
        u64(count);
    }

    const bytes& buffer() const { return bytes_; }
    std::size_t size() const { return bytes_.size(); }

private:
    bytes bytes_;
};

void write_header(Fixture& fixture, std::uint64_t kvs) {
    fixture.u32(kGgufMagic);
    fixture.u32(kSupportedGgufVersion);
    // No tensors: this load never reads tensor data.
    fixture.u64(/*value=*/0);
    fixture.u64(kvs);
}

void put_uint32(Fixture& fixture, std::string_view key, std::uint32_t value) {
    fixture.key_value(key, GgufValueType::kUint32);
    fixture.u32(value);
}

void put_int32(Fixture& fixture, std::string_view key, std::int32_t value) {
    fixture.key_value(key, GgufValueType::kInt32);
    fixture.u32(static_cast<std::uint32_t>(value));
}

void put_string(Fixture& fixture, std::string_view key, std::string_view value) {
    fixture.key_value(key, kString);
    fixture.string(value);
}

void put_string_array(Fixture& fixture, std::string_view key,
                      std::span<const std::string_view> items) {
    fixture.key_value(key, GgufValueType::kArray);
    fixture.array(kString, items.size());
    for (const std::string_view item : items) {
        fixture.string(item);
    }
}

// `scores` is written `float32` by converters, but the format tells readers to
// support both float widths, so a `float64` array must load too.
void put_float_array(Fixture& fixture, std::string_view key, std::span<const float> items) {
    fixture.key_value(key, GgufValueType::kArray);
    fixture.array(GgufValueType::kFloat32, items.size());
    for (const float item : items) {
        fixture.u32(std::bit_cast<std::uint32_t>(item));
    }
}

void put_double_array(Fixture& fixture, std::string_view key, std::span<const double> items) {
    fixture.key_value(key, GgufValueType::kArray);
    fixture.array(GgufValueType::kFloat64, items.size());
    for (const double item : items) {
        fixture.u64(std::bit_cast<std::uint64_t>(item));
    }
}

void put_int32_array(Fixture& fixture, std::string_view key, std::span<const std::int32_t> items) {
    fixture.key_value(key, GgufValueType::kArray);
    fixture.array(GgufValueType::kInt32, items.size());
    for (const std::int32_t item : items) {
        fixture.u32(static_cast<std::uint32_t>(item));
    }
}

struct Loaded {
    bytes input;
    std::vector<GgufMetadataEntry> entries;
    GgufValueStore store = GgufValueStore(0);
    GgufStatus parse_status = GgufStatus::kOk;
    TokenizerStatus status = TokenizerStatus::kOk;
    TokenizerVocabulary vocab{};
};

// Parses `fixture` the way a loader does — limits from the fixture's own size, header
// first, then the metadata block — and loads the vocabulary from what came back.
// The returned object owns the buffer, the value store and the entry list the
// vocabulary borrows, so nothing here dangles.
Loaded load(Fixture& fixture) {
    Loaded out;
    out.input = fixture.buffer();
    const auto limits = limits_for_file_size(out.input.size());
    out.store = GgufValueStore(limits.metadata_values);
    GgufHeader header;
    BoundedCursor cursor{out.input};
    out.parse_status = parse_gguf_header(cursor, limits, header);
    if (out.parse_status != GgufStatus::kOk) {
        return out;
    }
    out.parse_status = parse_metadata_block(cursor, header.metadata_kv_count, limits, out.store,
                                            out.entries);
    if (out.parse_status != GgufStatus::kOk) {
        return out;
    }
    out.status = load_tokenizer(out.entries, out.vocab);
    return out;
}

// The vocabulary the rest of the file is judged against: `<unk> <s> </s> hello`,
// with no merges and no added tokens.
constexpr std::string_view kVocabulary[] = {"<unk>", "<s>", "</s>", "hello"};

// Writes the header for `kvs` key/value pairs followed by the atomic vocabulary,
// so each test states its own key count instead of guessing one.
void atomic_header(Fixture& fixture, std::uint64_t kvs) {
    write_header(fixture, kvs);
    put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    // --- an atomic vocabulary loads, and nothing optional is invented ------
    {
        Fixture fixture;
        atomic_header(fixture, /*kvs=*/1);
        const Loaded loaded = load(fixture);
        assert(loaded.parse_status == GgufStatus::kOk);
        assert(loaded.status == TokenizerStatus::kOk);
        assert(loaded.vocab.tokens.size() == 4);
        assert(loaded.vocab.tokens[0].text == "<unk>");
        assert(loaded.vocab.tokens[3].text == "hello");
        assert(loaded.vocab.tokenizer_model_presence == FieldPresence::kAbsent);
        assert(loaded.vocab.tokenizer_model.empty());
        assert(loaded.vocab.scores_presence == FieldPresence::kAbsent);
        assert(loaded.vocab.token_types_presence == FieldPresence::kAbsent);
        assert(loaded.vocab.unknown_token_id_presence == FieldPresence::kAbsent);
        // Absent and zero are different facts, which is why 0 is not a default.
        assert(loaded.vocab.unknown_token_id == 0);
    }

    // --- the family is reported verbatim, whatever it spells ---------------
    {
        // A family the reference enumerates, and one it does not: the load must
        // not distinguish them, because pinning an allowlist would refuse a new
        // model the moment the ecosystem adds one.
        Fixture listed;
        atomic_header(listed, /*kvs=*/2);
        put_string(listed, "tokenizer.ggml.model", "gpt2");
        const Loaded a = load(listed);
        assert(a.status == TokenizerStatus::kOk);
        assert(a.vocab.tokenizer_model == "gpt2");
        assert(a.vocab.tokenizer_model_presence == FieldPresence::kPresent);

        Fixture unlisted;
        atomic_header(unlisted, /*kvs=*/2);
        put_string(unlisted, "tokenizer.ggml.model", "some-future-tokenizer");
        const Loaded b = load(unlisted);
        assert(b.status == TokenizerStatus::kOk);
        assert(b.vocab.tokenizer_model == "some-future-tokenizer");
    }

    // --- no vocabulary is a refusal, not an empty success ------------------
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/1);
        put_string(fixture, "general.name", "no tokenizer here");
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kMissingVocabulary);
        assert(std::string_view{tokenizer_status_error_code(loaded.status)} == "OKK-TKN-MALFORMED");
    }

    // --- an empty vocabulary is also a refusal -----------------------------
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/1);
        put_string_array(fixture, "tokenizer.ggml.tokens", {});
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kMissingVocabulary);
    }

    // --- merges are refused on their entries, not on their presence --------
    {
        Fixture fixture;
        atomic_header(fixture, /*kvs=*/2);
        const std::string_view merges[] = {"h e", "he l"};
        put_string_array(fixture, "tokenizer.ggml.merges", merges);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kMergeDependent);
        assert(std::string_view{tokenizer_status_error_code(loaded.status)} ==
               "OKK-TKN-MERGE-DEPENDENT");
    }
    {
        // An empty `merges` is the format's own statement that the vocabulary is
        // atomic, so it carries no capability this load lacks.
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        put_string_array(fixture, "tokenizer.ggml.merges", {});
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kOk);
    }

    // --- added tokens are refused on their entries too ---------------------
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        const std::string_view added[] = {"<|special|>"};
        put_string_array(fixture, "tokenizer.ggml.added_tokens", added);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kAddedTokenUnsupported);
        assert(std::string_view{tokenizer_status_error_code(loaded.status)} == "OKK-TKN-UNSUPPORTED");
    }
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        put_string_array(fixture, "tokenizer.ggml.added_tokens", {});
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kOk);
    }

    // --- the optional arrays are indexed by token id, so length matters ----
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        const float scores[] = {-12.0f, 0.0f};
        put_float_array(fixture, "tokenizer.ggml.scores", scores);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kVocabularyLengthMismatch);
    }
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        const std::int32_t types[] = {token_type::kUnknown, token_type::kControl};
        put_int32_array(fixture, "tokenizer.ggml.token_type", types);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kVocabularyLengthMismatch);
    }

    // --- a full-length score array loads under either float width ----------
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        const float scores[] = {-12.0f, -0.5f, 0.0f, 1.25f};
        put_float_array(fixture, "tokenizer.ggml.scores", scores);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kOk);
        assert(loaded.vocab.scores_presence == FieldPresence::kPresent);
        assert(loaded.vocab.scores.size() == 4);
        assert(loaded.vocab.scores[3].as_float32() == 1.25f);
    }
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        const double scores[] = {-12.0, -0.5, 0.0, 1.25};
        put_double_array(fixture, "tokenizer.ggml.scores", scores);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kOk);
        assert(loaded.vocab.scores[3].as_float64() == 1.25);
    }

    // --- every token type in the format's closed set is known --------------
    {
        const std::string_view wide[] = {"<unk>", "<s>", "</s>", "hello", "Ġthe", "Ġworld"};
        const std::int32_t types[] = {token_type::kNormal,    token_type::kUnknown,
                                      token_type::kControl,   token_type::kUserDefined,
                                      token_type::kUnused,    token_type::kByte};
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", wide);
        put_int32_array(fixture, "tokenizer.ggml.token_type", types);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kOk);
        assert(loaded.vocab.token_types_presence == FieldPresence::kPresent);
        assert(loaded.vocab.token_types.size() == 6);
    }
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        // 0 and 7 are outside the set the format enumerates. Unlike the family
        // and the file type, this set is closed, so both are refused.
        const std::int32_t bad[] = {token_type::kNormal, 0, token_type::kByte, 7};
        put_int32_array(fixture, "tokenizer.ggml.token_type", bad);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kUnknownTokenType);
        assert(std::string_view{tokenizer_status_error_code(loaded.status)} == "OKK-TKN-MALFORMED");
    }

    // --- a special token id must index the vocabulary ----------------------
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        put_uint32(fixture, "tokenizer.ggml.padding_token_id", 4);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kSpecialTokenOutOfRange);
        assert(std::string_view{tokenizer_status_error_code(loaded.status)} == "OKK-TKN-MALFORMED");
    }
    {
        // The last index is in range; one past it is not. `padding_token_id` is
        // absent here, so it must not be judged as if it were index zero.
        Fixture fixture;
        write_header(fixture, /*kvs=*/3);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        put_uint32(fixture, "tokenizer.ggml.unknown_token_id", 3);
        put_uint32(fixture, "tokenizer.ggml.separator_token_id", 0);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kOk);
        assert(loaded.vocab.unknown_token_id == 3);
        assert(loaded.vocab.unknown_token_id_presence == FieldPresence::kPresent);
        assert(loaded.vocab.separator_token_id == 0);
        assert(loaded.vocab.separator_token_id_presence == FieldPresence::kPresent);
        assert(loaded.vocab.padding_token_id_presence == FieldPresence::kAbsent);
    }
    {
        // `bos_token_id` belongs to the summary, but the range rule covers it
        // here too, because the vocabulary is what bounds it.
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        put_uint32(fixture, "tokenizer.ggml.bos_token_id", 99);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kSpecialTokenOutOfRange);
    }

    // --- a value this load refuses is reported, never coerced --------------
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        // `scores` is an array of floats; a string array is a different field.
        const std::string_view scores[] = {"a", "b", "c", "d"};
        put_string_array(fixture, "tokenizer.ggml.scores", scores);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kUnexpectedType);
    }
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        // The family names a tokenizer; an integer under that key is not one.
        put_int32(fixture, "tokenizer.ggml.model", 2);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kUnexpectedType);
    }
    {
        // A negative id is refused rather than narrowed into a valid one. The
        // status is the generic one because the failure is "this value is not a
        // token id", not "this id is out of range".
        Fixture fixture;
        write_header(fixture, /*kvs=*/2);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        put_int32(fixture, "tokenizer.ggml.padding_token_id", -1);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kUnexpectedType);
    }

    // --- an ambiguous key fails closed instead of picking one --------------
    {
        Fixture fixture;
        write_header(fixture, /*kvs=*/3);
        put_string_array(fixture, "tokenizer.ggml.tokens", kVocabulary);
        put_uint32(fixture, "tokenizer.ggml.padding_token_id", 1);
        put_uint32(fixture, "tokenizer.ggml.padding_token_id", 2);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kDuplicateMetadataKey);
        assert(loaded.vocab.tokens.empty());
    }

    // --- a rejected call leaves an empty vocabulary behind -----------------
    {
        Fixture fixture;
        atomic_header(fixture, /*kvs=*/2);
        const std::string_view merges[] = {"h e"};
        put_string_array(fixture, "tokenizer.ggml.merges", merges);
        const Loaded loaded = load(fixture);
        assert(loaded.status == TokenizerStatus::kMergeDependent);
        // Nothing partial survives: no borrowed span and no presence flag.
        assert(loaded.vocab.tokens.empty());
        assert(loaded.vocab.tokenizer_model.empty());
        assert(loaded.vocab.tokenizer_model_presence == FieldPresence::kAbsent);
        assert(loaded.vocab.padding_token_id_presence == FieldPresence::kAbsent);
    }

    // --- every status is named and mapped ----------------------------------
    {
        constexpr TokenizerStatus kAll[] = {
            TokenizerStatus::kOk,
            TokenizerStatus::kMissingVocabulary,
            TokenizerStatus::kMergeDependent,
            TokenizerStatus::kAddedTokenUnsupported,
            TokenizerStatus::kUnexpectedType,
            TokenizerStatus::kVocabularyLengthMismatch,
            TokenizerStatus::kUnknownTokenType,
            TokenizerStatus::kSpecialTokenOutOfRange,
            TokenizerStatus::kDuplicateMetadataKey,
        };
        for (const TokenizerStatus status : kAll) {
            assert(tokenizer_status_name(status) != nullptr);
            if (status == TokenizerStatus::kOk) {
                assert(tokenizer_status_error_code(status) == nullptr);
            } else {
                assert(tokenizer_status_error_code(status) != nullptr);
            }
        }
        assert(std::string_view{tokenizer_status_name(TokenizerStatus::kMergeDependent)} ==
               "merge-dependent vocabulary");
    }

    return 0;
}