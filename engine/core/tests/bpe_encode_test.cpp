// Encode/decode round-trip tests for issue #160 (REF-008, design §7.3 /
// OD-10). Fixtures are hand-built from the public GGUF vocabulary/merge
// form pinned in docs/references/gguf-spec.md (`gguf-spec-merges-element`),
// not reverse-engineered from a model file, so they stay valid without
// #105's corpus. The vocabulary merges "hello" through four ranks and
// "abc" through a precedence-sensitive chain.
#include <cassert>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "okaki/testing/assert_liveness.h"

#include "okaki/bpe_encode.h"
#include "okaki/bpe_merges.h"

using okaki::loader::BpeEncoder;
using okaki::loader::BpeMergeTable;
using okaki::loader::EncodeStatus;
using okaki::loader::GgufValue;
using okaki::loader::GgufValueType;

namespace {

GgufValue str(std::string_view text) {
    GgufValue value;
    value.type = GgufValueType::kString;
    value.text = text;
    return value;
}

std::vector<GgufValue> vocabulary() {
    return {str("h"), str("e"), str("l"), str("o"), str(" "),
            str("he"), str("ll"), str("hel"), str("hell"), str("hello"),
            str("a"), str("b"), str("c"), str("ab"), str("bc"), str("abc"),
            str("\n")};
}

std::vector<GgufValue> merges() {
    return {str("h e"), str("l l"), str("he ll"), str("hell o"),
            str("a b"), str("b c"), str("ab c")};
}

BpeMergeTable load_table(const std::vector<GgufValue>& tokens,
                         const std::vector<GgufValue>& merge_elements) {
    BpeMergeTable table;
    assert(table.load(merge_elements, tokens, std::span<const GgufValue>{}) ==
           okaki::loader::BpeMergeStatus::kOk);
    return table;
}

void test_encode_applies_merges_to_fixpoint() {
    const auto tokens = vocabulary();
    const BpeMergeTable table = load_table(tokens, merges());
    BpeEncoder encoder;
    assert(encoder.init(tokens) == EncodeStatus::kOk);
    std::vector<std::uint32_t> ids;
    assert(encoder.encode("hello hello", table, ids) == EncodeStatus::kOk);
    assert((ids == std::vector<std::uint32_t>{9, 4, 9}));
}

void test_encode_precedence_is_array_order() {
    // "a b" (rank 5) beats "b c" (rank 6): abc -> ab c -> abc, never a bc.
    const auto tokens = vocabulary();
    const BpeMergeTable table = load_table(tokens, merges());
    BpeEncoder encoder;
    assert(encoder.init(tokens) == EncodeStatus::kOk);
    std::vector<std::uint32_t> ids;
    assert(encoder.encode("abc", table, ids) == EncodeStatus::kOk);
    assert((ids == std::vector<std::uint32_t>{15}));
}

void test_encode_without_merges_is_atomic() {
    const auto tokens = vocabulary();
    const BpeMergeTable empty;
    BpeEncoder encoder;
    assert(encoder.init(tokens) == EncodeStatus::kOk);
    std::vector<std::uint32_t> ids;
    assert(encoder.encode("he", empty, ids) == EncodeStatus::kOk);
    assert((ids == std::vector<std::uint32_t>{0, 1}));
}

void test_round_trip() {
    const auto tokens = vocabulary();
    const BpeMergeTable table = load_table(tokens, merges());
    BpeEncoder encoder;
    assert(encoder.init(tokens) == EncodeStatus::kOk);
    for (const std::string_view text :
         {std::string_view{"hello hello"}, std::string_view{"abc\nhello"},
          std::string_view{""}, std::string_view{"  "}}) {
        std::vector<std::uint32_t> ids;
        assert(encoder.encode(text, table, ids) == EncodeStatus::kOk);
        std::string back;
        assert(encoder.decode(ids, back) == EncodeStatus::kOk);
        assert(back == text);
    }
}

void test_residual_without_vocabulary_entry_fails() {
    const auto tokens = vocabulary();
    const BpeMergeTable table = load_table(tokens, merges());
    BpeEncoder encoder;
    assert(encoder.init(tokens) == EncodeStatus::kOk);
    std::vector<std::uint32_t> ids{99};
    // 'z' has no vocabulary entry and no merge: no byte-split fallback.
    assert(encoder.encode("hello z", table, ids) == EncodeStatus::kResidualUnresolvable);
    assert(ids.empty());
    assert(okaki::loader::encode_status_error_code(EncodeStatus::kResidualUnresolvable) !=
           nullptr);
}

void test_decode_refuses_out_of_range_id() {
    const auto tokens = vocabulary();
    BpeEncoder encoder;
    assert(encoder.init(tokens) == EncodeStatus::kOk);
    std::string out;
    const std::vector<std::uint32_t> bad{static_cast<std::uint32_t>(tokens.size())};
    assert(encoder.decode(bad, out) == EncodeStatus::kTokenOutOfRange);
    assert(out.empty());
}

}  // namespace

int main() {
    test_encode_applies_merges_to_fixpoint();
    test_encode_precedence_is_array_order();
    test_encode_without_merges_is_atomic();
    test_round_trip();
    test_residual_without_vocabulary_entry_fails();
    test_decode_refuses_out_of_range_id();
    return 0;
}
