// GGUF metadata extraction tests (PR-024a, RT-ADM-002): every key this module
// reads must be classified into exactly one FieldPresence, nothing may be
// defaulted, and an ambiguous key must fail closed instead of picking one. The
// key names come from the observation `gguf-spec-metadata-keys` in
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

#include "okaki/gguf_metadata.h"
#include "okaki/gguf_reader.h"

using okaki::loader::extract_model_summary;
using okaki::loader::gguf_status_error_code;
using okaki::loader::gguf_status_name;
using okaki::loader::kMaxIdentifierBytes;
using okaki::loader::kSupportedGgufVersion;
using okaki::loader::limits_for_file_size;
using okaki::loader::parse_gguf_header;
using okaki::loader::parse_metadata_block;
using okaki::loader::BoundedCursor;
using okaki::loader::FieldPresence;
using okaki::loader::GgufHeader;
using okaki::loader::GgufMetadataEntry;
using okaki::loader::GgufModelSummary;
using okaki::loader::GgufStatus;
using okaki::loader::GgufValueStore;
using okaki::loader::GgufValueType;

namespace {

using bytes = std::vector<std::uint8_t>;

constexpr GgufValueType kString = GgufValueType::kString;

// Minimal hand-built GGUF writer. Nothing here is shared with production code.
class Fixture {
public:
    void u8(std::uint8_t value) { bytes_.push_back(value); }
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

void write_header(Fixture& f, std::uint64_t kvs) {
    f.u32(okaki::loader::kGgufMagic);
    f.u32(kSupportedGgufVersion);
    // No tensors: this extraction never reads tensor data.
    f.u64(/*value=*/0);
    f.u64(kvs);
}

void put_uint32(Fixture& f, std::string_view key, std::uint32_t value) {
    f.key_value(key, GgufValueType::kUint32);
    f.u32(value);
}

void put_uint64(Fixture& f, std::string_view key, std::uint64_t value) {
    f.key_value(key, GgufValueType::kUint64);
    f.u64(value);
}

void put_int8(Fixture& f, std::string_view key, std::int8_t value) {
    f.key_value(key, GgufValueType::kInt8);
    f.u8(static_cast<std::uint8_t>(value));
}

void put_int16(Fixture& f, std::string_view key, std::int16_t value) {
    f.key_value(key, GgufValueType::kInt16);
    const auto raw = static_cast<std::uint16_t>(value);
    f.u8(raw & 0xFFu);
    f.u8((raw >> 8) & 0xFFu);
}

void put_int32(Fixture& f, std::string_view key, std::int32_t value) {
    f.key_value(key, GgufValueType::kInt32);
    f.u32(static_cast<std::uint32_t>(value));
}

void put_int64(Fixture& f, std::string_view key, std::int64_t value) {
    f.key_value(key, GgufValueType::kInt64);
    f.u64(static_cast<std::uint64_t>(value));
}

void put_bool(Fixture& f, std::string_view key, bool value) {
    f.key_value(key, GgufValueType::kBool);
    f.u8(value ? 1 : 0);
}

void put_float32(Fixture& f, std::string_view key, float value) {
    f.key_value(key, GgufValueType::kFloat32);
    f.u32(std::bit_cast<std::uint32_t>(value));
}

void put_string(Fixture& f, std::string_view key, std::string_view value) {
    f.key_value(key, kString);
    f.string(value);
}

void put_string_array(Fixture& f, std::string_view key,
                      std::span<const std::string_view> items) {
    f.key_value(key, GgufValueType::kArray);
    f.array(kString, items.size());
    for (const std::string_view item : items) {
        f.string(item);
    }
}

void put_uint32_array(Fixture& f, std::string_view key,
                      std::span<const std::uint32_t> items) {
    f.key_value(key, GgufValueType::kArray);
    f.array(GgufValueType::kUint32, items.size());
    for (const std::uint32_t item : items) {
        f.u32(item);
    }
}

struct Extracted {
    bytes input;
    std::vector<GgufMetadataEntry> entries;
    GgufValueStore store = GgufValueStore(0);
    GgufStatus status = GgufStatus::kOk;
    GgufModelSummary summary{};
};

// Parses `f` the way a loader does — limits from the fixture's own size, header
// first, then the metadata block — and extracts the summary from what came back.
// The returned object owns the buffer, the value store and the entry list the
// summary borrows, so nothing here dangles.
Extracted extract(Fixture& f) {
    Extracted out;
    out.input = f.buffer();
    const auto limits = limits_for_file_size(out.input.size());
    out.store = GgufValueStore(limits.metadata_values);
    GgufHeader header;
    BoundedCursor cursor{out.input};
    out.status = parse_gguf_header(cursor, limits, header);
    if (out.status != GgufStatus::kOk) {
        return out;
    }
    out.status = parse_metadata_block(cursor, header.metadata_kv_count, limits, out.store,
                                      out.entries);
    if (out.status != GgufStatus::kOk) {
        return out;
    }
    out.status = extract_model_summary(out.entries, out.summary);
    return out;
}

// A fixture carrying all nine extracted keys with values the summary reports
// verbatim.
Fixture complete_fixture() {
    Fixture f;
    write_header(f, /*kvs=*/9);
    put_string(f, "general.architecture", "llama");
    put_uint32(f, "general.quantization_version", 46);
    put_uint32(f, "general.file_type", 15);
    put_string(f, "tokenizer.ggml.model", "llama");
    const std::string_view vocabulary[] = {"<unk>", "<s>", "</s>", "hello"};
    const std::string_view merges[] = {"t i", "h e"};
    put_string_array(f, "tokenizer.ggml.tokens", vocabulary);
    put_string_array(f, "tokenizer.ggml.merges", merges);
    put_uint32(f, "tokenizer.ggml.bos_token_id", 1);
    put_uint32(f, "tokenizer.ggml.eos_token_id", 2);
    put_string(f, "tokenizer.chat_template",
               "{{ bos_token }}{% for m in messages %}{{ m.role }}: {{ m.content }}\n"
               "{% endfor %}");
    return f;
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    // --- an empty metadata block reports absence, not defaults ------------
    {
        Fixture f;
        write_header(f, /*kvs=*/0);
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.architecture_presence == FieldPresence::kAbsent);
        assert(out.summary.architecture.empty());
        assert(out.summary.quantization_version_presence == FieldPresence::kAbsent);
        assert(out.summary.quantization_version == 0);
        assert(out.summary.file_type_presence == FieldPresence::kAbsent);
        assert(out.summary.tokenizer_model_presence == FieldPresence::kAbsent);
        assert(out.summary.vocabulary_size_presence == FieldPresence::kAbsent);
        assert(out.summary.vocabulary_size == 0);
        assert(out.summary.merge_count_presence == FieldPresence::kAbsent);
        assert(out.summary.bos_token_id_presence == FieldPresence::kAbsent);
        assert(out.summary.eos_token_id_presence == FieldPresence::kAbsent);
        assert(out.summary.chat_template_presence == FieldPresence::kAbsent);
        assert(out.summary.chat_template.empty());
    }

    // --- keys this module does not read are ignored -----------------------
    {
        Fixture f;
        write_header(f, /*kvs=*/4);
        put_string(f, "general.name", "a model");
        put_string(f, "general.author", "someone");
        put_uint32(f, "general.alignment", 32);
        put_uint32(f, "tokenizer.ggml.padding_token_id", 0);
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.architecture_presence == FieldPresence::kAbsent);
        assert(out.summary.file_type_presence == FieldPresence::kAbsent);
    }

    // --- every key present, reported verbatim -----------------------------
    {
        Fixture complete = complete_fixture();
        const Extracted out = extract(complete);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.architecture_presence == FieldPresence::kPresent);
        assert(out.summary.architecture == "llama");
        assert(out.summary.quantization_version_presence == FieldPresence::kPresent);
        assert(out.summary.quantization_version == 46);
        assert(out.summary.file_type_presence == FieldPresence::kPresent);
        // The majority-tensor code is reported, not interpreted: 15 is MOSTLY_Q4_K.
        assert(out.summary.file_type == 15);
        assert(out.summary.tokenizer_model_presence == FieldPresence::kPresent);
        assert(out.summary.tokenizer_model == "llama");
        assert(out.summary.vocabulary_size_presence == FieldPresence::kPresent);
        assert(out.summary.vocabulary_size == 4);
        assert(out.summary.merge_count_presence == FieldPresence::kPresent);
        assert(out.summary.merge_count == 2);
        assert(out.summary.bos_token_id_presence == FieldPresence::kPresent);
        assert(out.summary.bos_token_id == 1);
        assert(out.summary.eos_token_id_presence == FieldPresence::kPresent);
        assert(out.summary.eos_token_id == 2);
        assert(out.summary.chat_template_presence == FieldPresence::kPresent);
    }

    // --- a model family outside the enumerated set is reported, not refused
    {
        Fixture f;
        write_header(f, /*kvs=*/2);
        put_string(f, "tokenizer.ggml.model", "some-new-family");
        put_uint32(f, "general.file_type", 999);
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.tokenizer_model_presence == FieldPresence::kPresent);
        assert(out.summary.tokenizer_model == "some-new-family");
        assert(out.summary.file_type_presence == FieldPresence::kPresent);
        assert(out.summary.file_type == 999);
    }

    // --- an identifier is not spelled with anything else ------------------
    {
        // The shape rule allows the separators a converter emits between letters
        // and digits, and allows either case; it refuses whitespace, control
        // characters, quotes, separators that could open a path or a header, and
        // non-ASCII. See the `gguf-spec-metadata-keys` record.
        const std::string_view bad[] = {"",       "llama 3", "llama\t3", "llama\n",
                                        "llama\"3", "llama/3", "llama:3", "llama\\3",
                                        "llama\x01", std::string_view("llam\xe4")};
        for (const std::string_view value : bad) {
            Fixture f;
            write_header(f, /*kvs=*/1);
            put_string(f, "general.architecture", value);
            const Extracted out = extract(f);
            assert(out.status == GgufStatus::kOk);
            // A rejected value does not reach the field at all.
            assert(out.summary.architecture_presence == FieldPresence::kInvalidValue);
            assert(out.summary.architecture.empty());
        }
        const std::string_view good[] = {"llama", "Llama", "llama_2", "llama-3",
                                         "llama.3", "qwen2moe"};
        for (const std::string_view value : good) {
            Fixture f;
            write_header(f, /*kvs=*/1);
            put_string(f, "general.architecture", value);
            const Extracted out = extract(f);
            assert(out.status == GgufStatus::kOk);
            assert(out.summary.architecture_presence == FieldPresence::kPresent);
            assert(out.summary.architecture == value);
        }
    }

    // --- an identifier past okaki's bound is an invalid value -------------
    {
        Fixture f;
        write_header(f, /*kvs=*/1);
        put_string(f, "general.architecture", std::string(kMaxIdentifierBytes + 1, 'a'));
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.architecture_presence == FieldPresence::kInvalidValue);

        Fixture exact;
        write_header(exact, /*kvs=*/1);
        put_string(exact, "general.architecture",
                   std::string(kMaxIdentifierBytes, 'a'));
        const Extracted bounded = extract(exact);
        assert(bounded.summary.architecture_presence == FieldPresence::kPresent);
    }

    // --- an empty tokenizer family is not an identifier -------------------
    {
        Fixture f;
        write_header(f, /*kvs=*/1);
        put_string(f, "tokenizer.ggml.model", "");
        const Extracted out = extract(f);
        assert(out.summary.tokenizer_model_presence == FieldPresence::kInvalidValue);
    }

    // --- integers: every accepted width, and the ones that are not --------
    {
        // A uint32 field accepts any integer width, per the reference's note
        // that readers should handle both 32- and 64-bit declarations.
        Fixture f;
        write_header(f, /*kvs=*/4);
        put_uint64(f, "general.file_type", 7);
        put_int32(f, "general.quantization_version", 46);
        put_int8(f, "tokenizer.ggml.bos_token_id", 1);
        put_uint32(f, "tokenizer.ggml.eos_token_id", 2);
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.file_type == 7);
        assert(out.summary.quantization_version == 46);
        assert(out.summary.bos_token_id == 1);
        assert(out.summary.eos_token_id == 2);
    }

    // --- a negative integer at any declared width is an invalid value -----
    {
        Fixture f;
        write_header(f, /*kvs=*/4);
        put_int8(f, "tokenizer.ggml.bos_token_id", -1);
        put_int16(f, "tokenizer.ggml.eos_token_id", -2);
        put_int32(f, "general.file_type", -3);
        put_int64(f, "general.quantization_version", -4);
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.bos_token_id_presence == FieldPresence::kInvalidValue);
        assert(out.summary.eos_token_id_presence == FieldPresence::kInvalidValue);
        assert(out.summary.file_type_presence == FieldPresence::kInvalidValue);
        assert(out.summary.quantization_version_presence == FieldPresence::kInvalidValue);
        // An invalid value never overwrites the destination.
        assert(out.summary.bos_token_id == 0);
        assert(out.summary.file_type == 0);
    }

    // --- a value too wide for its field is not truncated ------------------
    {
        Fixture f;
        write_header(f, /*kvs=*/2);
        put_uint64(f, "general.file_type", 0x1'0000'0000ull);
        put_uint64(f, "tokenizer.ggml.bos_token_id", 0xFFFF'FFFFull);
        const Extracted out = extract(f);
        assert(out.summary.file_type_presence == FieldPresence::kInvalidValue);
        assert(out.summary.bos_token_id_presence == FieldPresence::kPresent);
        assert(out.summary.bos_token_id == 0xFFFF'FFFFu);
    }

    // --- non-integer types are an unexpected type -------------------------
    {
        Fixture f;
        write_header(f, /*kvs=*/4);
        const std::string_view scalar_array[] = {"1"};
        put_string(f, "general.architecture", "llama");
        put_bool(f, "general.file_type", true);
        put_float32(f, "general.quantization_version", 46.0f);
        put_string_array(f, "tokenizer.ggml.bos_token_id", scalar_array);
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.file_type_presence == FieldPresence::kUnexpectedType);
        assert(out.summary.quantization_version_presence == FieldPresence::kUnexpectedType);
        assert(out.summary.bos_token_id_presence == FieldPresence::kUnexpectedType);
    }

    // --- arrays: element type is part of the contract ---------------------
    {
        Fixture f;
        write_header(f, /*kvs=*/3);
        const std::uint32_t ids[] = {1, 2, 3};
        const std::string_view one_name[] = {"llama"};
        put_uint32_array(f, "tokenizer.ggml.tokens", ids);
        put_uint32(f, "tokenizer.ggml.merges", 2);
        put_string_array(f, "general.architecture", one_name);
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        // A vocabulary that is not a list of strings is not a vocabulary.
        assert(out.summary.vocabulary_size_presence == FieldPresence::kUnexpectedType);
        assert(out.summary.vocabulary_size == 0);
        // A scalar where an array is required.
        assert(out.summary.merge_count_presence == FieldPresence::kUnexpectedType);
        // An array where a string is required.
        assert(out.summary.architecture_presence == FieldPresence::kUnexpectedType);
    }

    // --- an empty array reports its zero count ----------------------------
    {
        Fixture f;
        write_header(f, /*kvs=*/2);
        put_string_array(f, "tokenizer.ggml.tokens", {});
        put_string_array(f, "tokenizer.ggml.merges", {});
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.vocabulary_size_presence == FieldPresence::kPresent);
        assert(out.summary.vocabulary_size == 0);
        assert(out.summary.merge_count == 0);
    }

    // --- an empty array still declares the right element type -------------
    {
        Fixture f;
        write_header(f, /*kvs=*/1);
        // Zero elements, but the declaration says the array holds uint32. The
        // wrong type is reported rather than read as an empty vocabulary.
        put_uint32_array(f, "tokenizer.ggml.tokens", {});
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
        assert(out.summary.vocabulary_size_presence == FieldPresence::kUnexpectedType);
        assert(out.summary.vocabulary_size == 0);
    }

    // --- the chat template is carried byte for byte -----------------------
    {
        const std::string_view template_text =
            "{%- if messages[0].role == 'system' -%}\n"
            "  {{ '<|begin_of_text|>' }}\n"
            "{%- else -%}\n"
            "{% endif %}\n";
        Fixture f;
        write_header(f, /*kvs=*/1);
        put_string(f, "tokenizer.chat_template", template_text);
        const Extracted out = extract(f);
        assert(out.summary.chat_template_presence == FieldPresence::kPresent);
        assert(out.summary.chat_template.size() == template_text.size());
        assert(out.summary.chat_template == template_text);
    }

    // --- an ambiguous key fails closed and leaves the summary alone -------
    {
        Fixture f;
        write_header(f, /*kvs=*/2);
        put_uint32(f, "general.file_type", 4);
        put_uint32(f, "general.file_type", 15);
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kDuplicateMetadataKey);
        assert(out.summary.file_type_presence == FieldPresence::kAbsent);
        assert(out.summary.file_type == 0);
        assert(std::string_view{gguf_status_error_code(out.status)} ==
               "OKK-MDL-GGUF-MALFORMED");
    }

    // --- a duplicate key this module does not read is not its problem -----
    {
        Fixture f;
        write_header(f, /*kvs=*/2);
        put_string(f, "general.name", "first");
        put_string(f, "general.name", "second");
        const Extracted out = extract(f);
        assert(out.status == GgufStatus::kOk);
    }

    // --- a successful call overwrites every field it reports -------------
    {
        Fixture f = complete_fixture();
        const Extracted full = extract(f);
        GgufModelSummary cleared{};
        const GgufStatus status =
            extract_model_summary(std::span<const GgufMetadataEntry>(full.entries).first(1),
                                  cleared);
        assert(status == GgufStatus::kOk);
        assert(cleared.architecture_presence == FieldPresence::kPresent);
        assert(cleared.file_type_presence == FieldPresence::kAbsent);
        assert(cleared.file_type == 0);
        assert(cleared.chat_template_presence == FieldPresence::kAbsent);
    }

    // --- the new status is named and mapped like the others ---------------
    {
        assert(std::string_view{gguf_status_name(GgufStatus::kDuplicateMetadataKey)} ==
               "duplicate metadata key");
    }

    return 0;
}