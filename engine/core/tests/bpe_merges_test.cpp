// BPE merge table tests (PR-025c, REF-008 and RT-MOD-006/011): the fixed
// merge semantics from OD-10 (design §16) and the observation
// `gguf-spec-merges-element` in docs/references/gguf-spec.md must be applied
// exactly — precedence is the array order, application is to a fixpoint — and
// every ambiguous, malformed, or out-of-vocabulary table must be refused
// fail-closed with the registered error code.
//
// Unlike the tokenizer tests, the fixtures here build `GgufValue` and
// `GgufMetadataEntry` directly: every borrowed view points at static string
// literals, so no GGUF byte sequence is needed for the values this module
// reads. The `load_tokenizer` integration cases go through the same
// parsed-entry shape the reader produces.
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/bpe_merges.h"
#include "okaki/tokenizer.h"

using okaki::loader::bpe_merge_status_error_code;
using okaki::loader::bpe_merge_status_name;
using okaki::loader::load_tokenizer;
using okaki::loader::tokenizer_status_error_code;
using okaki::loader::BpeMergeStatus;
using okaki::loader::BpeMergePair;
using okaki::loader::BpeMergeTable;
using okaki::loader::GgufMetadataEntry;
using okaki::loader::GgufValue;
using okaki::loader::GgufValueType;
using okaki::loader::TokenizerStatus;
using okaki::loader::TokenizerVocabulary;

namespace {

constexpr GgufValueType kString = GgufValueType::kString;

GgufValue make_string(std::string_view text) {
    GgufValue value;
    value.type = kString;
    value.text = text;
    return value;
}

GgufValue make_uint32(std::uint32_t integer) {
    GgufValue value;
    value.type = GgufValueType::kUint32;
    value.integer = integer;
    return value;
}

GgufValue make_string_array(std::span<const GgufValue> elements) {
    GgufValue value;
    value.type = GgufValueType::kArray;
    value.element_type = kString;
    value.elements = elements;
    return value;
}

GgufMetadataEntry make_entry(std::string_view key, GgufValue value) {
    return GgufMetadataEntry{.key = key, .value = value};
}

// The known-answer vocabulary the pinned observation's worked form merges
// through: "hello" reduces via exactly the four ranks the table declares.
std::vector<GgufValue> hello_vocabulary() {
    return {
        make_string("<unk>"), make_string("<s>"), make_string("</s>"),
        make_string("h"),     make_string("e"),   make_string("l"),
        make_string("o"),     make_string("he"),  make_string("ll"),
        make_string("hell"),  make_string("hello"),
    };
}

// The merge chain "hello" reduces through, in the array's precedence order:
// each rule's result is the next rule's (or the final token's) left piece.
std::vector<GgufValue> hello_merges() {
    return {
        make_string("h e"), make_string("l l"), make_string("he ll"), make_string("hell o"),
    };
}

// Loads `merges` against `tokens` (and `types` when non-empty).
BpeMergeStatus load(BpeMergeTable& out, const std::vector<GgufValue>& tokens,
                    const std::vector<GgufValue>& merges,
                    const std::vector<GgufValue>& types = {}) {
    return out.load(merges, tokens, types);
}

void test_status_names_and_codes() {
    // Every status is named — a name-free status cannot be logged usefully.
    const BpeMergeStatus all[] = {
        BpeMergeStatus::kOk,
        BpeMergeStatus::kUnexpectedType,
        BpeMergeStatus::kEmptyElement,
        BpeMergeStatus::kMissingSeparator,
        BpeMergeStatus::kMultipleSeparators,
        BpeMergeStatus::kEmptyPiece,
        BpeMergeStatus::kTokenTypeMismatch,
        BpeMergeStatus::kDuplicateMetadataKey,
        BpeMergeStatus::kUnresolvablePiece,
        BpeMergeStatus::kDuplicatePair,
        BpeMergeStatus::kReservedResultType,
    };
    for (const BpeMergeStatus status : all) {
        assert(bpe_merge_status_name(status) != nullptr);
    }
    assert(bpe_merge_status_name(static_cast<BpeMergeStatus>(200)) == nullptr);

    // kOk has no code; the shape group is a bad file, the semantic group the
    // merge table okaki refuses to apply (registry codes, #157 Q2).
    assert(bpe_merge_status_error_code(BpeMergeStatus::kOk) == nullptr);
    assert(std::string_view{
               bpe_merge_status_error_code(BpeMergeStatus::kUnexpectedType)} ==
           "OKK-TKN-MALFORMED");
    assert(std::string_view{
               bpe_merge_status_error_code(BpeMergeStatus::kEmptyElement)} ==
           "OKK-TKN-MALFORMED");
    assert(std::string_view{
               bpe_merge_status_error_code(BpeMergeStatus::kMissingSeparator)} ==
           "OKK-TKN-MALFORMED");
    assert(std::string_view{
               bpe_merge_status_error_code(BpeMergeStatus::kMultipleSeparators)} ==
           "OKK-TKN-MALFORMED");
    assert(std::string_view{bpe_merge_status_error_code(BpeMergeStatus::kEmptyPiece)} ==
           "OKK-TKN-MALFORMED");
    assert(std::string_view{
               bpe_merge_status_error_code(BpeMergeStatus::kTokenTypeMismatch)} ==
           "OKK-TKN-MALFORMED");
    assert(std::string_view{
               bpe_merge_status_error_code(BpeMergeStatus::kDuplicateMetadataKey)} ==
           "OKK-TKN-MALFORMED");
    assert(std::string_view{
               bpe_merge_status_error_code(BpeMergeStatus::kUnresolvablePiece)} ==
           "OKK-TKN-MERGE-DEPENDENT");
    assert(std::string_view{bpe_merge_status_error_code(BpeMergeStatus::kDuplicatePair)} ==
           "OKK-TKN-MERGE-DEPENDENT");
    assert(std::string_view{
               bpe_merge_status_error_code(BpeMergeStatus::kReservedResultType)} ==
           "OKK-TKN-MERGE-DEPENDENT");
    assert(bpe_merge_status_error_code(static_cast<BpeMergeStatus>(200)) == nullptr);
}

void test_known_answer_hello() {
    BpeMergeTable table;
    assert(load(table, hello_vocabulary(), hello_merges()) == BpeMergeStatus::kOk);
    assert(!table.empty());

    // The rules keep the array's precedence: index 0 is the highest.
    const std::span<const BpeMergePair> rules = table.rules();
    assert(rules.size() == 4);
    assert(rules[0].left == "h" && rules[0].right == "e");
    assert(rules[1].left == "l" && rules[1].right == "l");
    assert(rules[2].left == "he" && rules[2].right == "ll");
    assert(rules[3].left == "hell" && rules[3].right == "o");

    // The known answer: "hello" merges through all four ranks to one unit,
    // and the partition only re-cuts the piece — the units rejoin to it,
    // byte for byte.
    std::vector<std::string_view> out;
    table.apply("hello", out);
    const std::vector<std::string_view> expected{"hello"};
    assert(out == expected);
    std::string rejoined;
    for (const std::string_view unit : out) {
        rejoined.append(unit);
    }
    assert(rejoined == "hello");
}

void test_precedence_is_array_order() {
    // Both rules fire on "aab", but only one order is the declared one:
    // ("a","b") at rank 0 merges first, leaving ("a","ab"); the reversed
    // array would leave ("aa","b") instead.
    const std::vector<GgufValue> tokens{
        make_string("a"), make_string("b"), make_string("aa"), make_string("ab")};
    BpeMergeTable table;
    assert(load(table, tokens, {make_string("a b"), make_string("a a")}) ==
           BpeMergeStatus::kOk);

    std::vector<std::string_view> out;
    table.apply("aab", out);
    const std::vector<std::string_view> expected{"a", "ab"};
    assert(out == expected);

    // The same table with the ranks swapped decides the other way.
    BpeMergeTable swapped;
    assert(load(swapped, tokens, {make_string("a a"), make_string("a b")}) ==
           BpeMergeStatus::kOk);
    swapped.apply("aab", out);
    const std::vector<std::string_view> expected_swapped{"aa", "b"};
    assert(out == expected_swapped);
}

void test_iterative_application() {
    // One rule firing at several non-overlapping positions in one pass, then
    // a second pass finding nothing: [a,b,a,b] -> [ab,ab].
    const std::vector<GgufValue> tokens{
        make_string("a"), make_string("b"), make_string("aa"),
        make_string("bb"), make_string("ab")};
    BpeMergeTable table;
    assert(load(table, tokens,
                {make_string("a b"), make_string("a a"), make_string("b b")}) ==
           BpeMergeStatus::kOk);

    std::vector<std::string_view> out;
    table.apply("abab", out);
    const std::vector<std::string_view> expected{"ab", "ab"};
    assert(out == expected);

    // The "hello" table chains four ranks in dependency order — a fixpoint,
    // not a single pass — and a unit never merges across the piece boundary.
    BpeMergeTable chained;
    assert(load(chained, hello_vocabulary(), hello_merges()) == BpeMergeStatus::kOk);
    chained.apply("hello", out);
    assert(out == std::vector<std::string_view>{"hello"});
}

void test_split_at_first_separator_only() {
    // A second 0x20 is a shape malformation even when both halves resolve: the
    // pinned invariant is that a piece contains no 0x20 (a space inside a
    // piece is written as the replacement character), so "a b c" is not a
    // merge the pinned encoding describes. The vocabulary carries "b c" and
    // "ab c" here, so lookups would succeed — the refusal is the shape check,
    // not a lookup failure hiding behind it.
    const std::vector<GgufValue> tokens{
        make_string("a"), make_string("b c"), make_string("ab c")};
    BpeMergeTable table;
    assert(load(table, tokens, {make_string("a b c")}) == BpeMergeStatus::kMultipleSeparators);
}

void test_shape_malformations() {
    const std::vector<GgufValue> tokens{
        make_string("h"), make_string("e"), make_string("he")};

    // Not a string (unreachable through load_tokenizer, which judges element
    // types first; judged here so a standalone caller cannot pass one in).
    BpeMergeTable table;
    const GgufValue not_a_string = make_uint32(7);
    assert(load(table, tokens, {not_a_string}) == BpeMergeStatus::kUnexpectedType);

    // Empty element: neither piece nor separator.
    assert(load(table, tokens, {make_string("")}) == BpeMergeStatus::kEmptyElement);

    // No 0x20 at all.
    assert(load(table, tokens, {make_string("he")}) == BpeMergeStatus::kMissingSeparator);

    // More than one 0x20.
    assert(load(table, tokens, {make_string("h e l")}) == BpeMergeStatus::kMultipleSeparators);

    // An empty piece on either side of the separator: " h", "h ", and " ".
    assert(load(table, tokens, {make_string(" h")}) == BpeMergeStatus::kEmptyPiece);
    assert(load(table, tokens, {make_string("h ")}) == BpeMergeStatus::kEmptyPiece);
    assert(load(table, tokens, {make_string(" ")}) == BpeMergeStatus::kEmptyPiece);

    // A rejected load leaves the table empty, never half-loaded — not even the
    // rules of a valid prefix: a good element followed by a malformed one is
    // refused whole, and the refused table applies nothing.
    BpeMergeTable reused;
    const std::vector<GgufValue> prefix_then_bad{make_string("h e"), make_string("nospace")};
    assert(reused.load(prefix_then_bad, tokens, {}) == BpeMergeStatus::kMissingSeparator);
    assert(reused.empty());
    std::vector<std::string_view> pieces;
    reused.apply("he", pieces);
    // No rule fired: the refused load left nothing behind.
    const std::vector<std::string_view> atomic_pieces{"h", "e"};
    assert(pieces == atomic_pieces);
    assert(load(reused, tokens, {make_string("h e")}) == BpeMergeStatus::kOk);
    assert(reused.rules().size() == 1);
}

void test_unresolvable_pieces() {
    const std::vector<GgufValue> tokens{
        make_string("<unk>"), make_string("h"), make_string("e"), make_string("he")};

    // A piece outside the vocabulary, on either side.
    BpeMergeTable table;
    assert(load(table, tokens, {make_string("h z")}) == BpeMergeStatus::kUnresolvablePiece);
    assert(load(table, tokens, {make_string("q e")}) == BpeMergeStatus::kUnresolvablePiece);

    // A piece the vocabulary repeats: "exactly one entry" has no answer, so
    // the table is refused rather than picking an occurrence.
    const std::vector<GgufValue> duplicated{
        make_string("<unk>"), make_string("h"), make_string("h"),
        make_string("e"),     make_string("he")};
    assert(load(table, duplicated, {make_string("h e")}) == BpeMergeStatus::kUnresolvablePiece);
}

void test_duplicate_pair() {
    // The same ordered pair at two ranks: precedence — the whole meaning of
    // the array order — is ambiguous, so the table is refused.
    const std::vector<GgufValue> tokens{
        make_string("a"), make_string("b"), make_string("ab")};
    BpeMergeTable table;
    assert(load(table, tokens, {make_string("a b"), make_string("a b")}) ==
           BpeMergeStatus::kDuplicatePair);

    // Reversed pieces are a different pair, not a duplicate.
    BpeMergeTable reversed;
    assert(load(reversed, tokens, {make_string("a b"), make_string("b a")}) ==
           BpeMergeStatus::kOk);
}

void test_reserved_result_type() {
    // Token types: normal, normal, control — the control entry is the result
    // of the merge "a b" -> "ab".
    const std::vector<GgufValue> tokens{
        make_string("a"), make_string("b"), make_string("ab")};
    const std::vector<GgufValue> control_types{
        make_uint32(1), make_uint32(1), make_uint32(3)};
    BpeMergeTable table;
    assert(load(table, tokens, {make_string("a b")}, control_types) ==
           BpeMergeStatus::kReservedResultType);

    // `unused` is reserved the same way.
    const std::vector<GgufValue> unused_types{
        make_uint32(1), make_uint32(1), make_uint32(5)};
    assert(load(table, tokens, {make_string("a b")}, unused_types) ==
           BpeMergeStatus::kReservedResultType);

    // With no `token_type` array the result check has nothing to consult and
    // passes vacuously — the same table loads.
    assert(load(table, tokens, {make_string("a b")}) == BpeMergeStatus::kOk);

    // Defensive: a `token_type` array of the wrong length, or an entry that is
    // not an integer, cannot index the type by token id.
    const std::vector<GgufValue> short_types{make_uint32(1)};
    assert(load(table, tokens, {make_string("a b")}, short_types) ==
           BpeMergeStatus::kTokenTypeMismatch);
    const std::vector<GgufValue> stringy_types{make_uint32(1), make_uint32(1), make_string("1")};
    assert(load(table, tokens, {make_string("a b")}, stringy_types) ==
           BpeMergeStatus::kTokenTypeMismatch);
}

void test_result_outside_vocabulary_is_allowed() {
    // A merge may produce an intermediate string the final vocabulary never
    // promoted to a token; such a residual piece fails the encode, not the
    // load. The table must load and apply.
    const std::vector<GgufValue> tokens{make_string("a"), make_string("b")};
    BpeMergeTable table;
    assert(load(table, tokens, {make_string("a b")}) == BpeMergeStatus::kOk);

    std::vector<std::string_view> out;
    table.apply("ab", out);
    assert(out == std::vector<std::string_view>{"ab"});
}

void test_empty_table_partitions_to_code_points() {
    // No rules at all (absent or empty `merges`): apply leaves the piece as
    // its code-point partition.
    BpeMergeTable table;
    const std::vector<GgufValue> tokens{make_string("a")};
    assert(load(table, tokens, {}) == BpeMergeStatus::kOk);
    assert(table.empty());

    std::vector<std::string_view> out;
    table.apply("hello", out);
    assert(out.size() == 5);
    assert(out[0] == "h" && out[4] == "o");

    // An empty piece partitions to nothing, and `apply` overwrites `out`
    // rather than appending to what a previous call left there.
    out = {std::string_view{"junk"}};
    table.apply("", out);
    assert(out.empty());

    // Multi-byte pieces are single units, and a merge over a multi-byte piece
    // fires like any other: the unitisation is code points, not octets.
    const std::vector<GgufValue> accented{
        make_string("\xC3\xA9"), make_string("x"), make_string("\xC3\xA9x")};
    BpeMergeTable accented_table;
    assert(load(accented_table, accented, {make_string("\xC3\xA9 x")}) == BpeMergeStatus::kOk);
    accented_table.apply("\xC3\xA9x", out);
    assert(out == std::vector<std::string_view>{"\xC3\xA9x"});

    BpeMergeTable atomic;
    assert(load(atomic, tokens, {}) == BpeMergeStatus::kOk);
    atomic.apply("\xC3\xA9x", out);
    assert(out.size() == 2);
    assert(out[0] == "\xC3\xA9" && out[1] == "x");
}

void test_entries_overload() {
    const std::vector<GgufValue> tokens{
        make_string("a"), make_string("b"), make_string("ab")};
    const std::vector<GgufValue> merges = {make_string("a b")};

    // An absent key succeeds with an empty table — the format's own meaning of
    // "the tokens are atomic".
    BpeMergeTable table;
    const std::span<const GgufMetadataEntry> no_entries{};
    assert(table.load(no_entries, tokens, {}) == BpeMergeStatus::kOk);
    assert(table.empty());

    const GgufMetadataEntry merges_entry{.key = "tokenizer.ggml.merges",
                                         .value = make_string_array(merges)};
    const std::span<const GgufMetadataEntry> one_entry{&merges_entry, 1};
    assert(table.load(one_entry, tokens, {}) == BpeMergeStatus::kOk);
    assert(table.rules().size() == 1);

    // A duplicated key is refused rather than resolved by order. Two real
    // entries: a span of extent 2 over a single entry would read past it.
    const GgufMetadataEntry duplicated_pair[2] = {merges_entry, merges_entry};
    const std::span<const GgufMetadataEntry> two_entries{duplicated_pair};
    assert(table.load(two_entries, tokens, {}) == BpeMergeStatus::kDuplicateMetadataKey);
    assert(table.empty());

    // The value is judged by shape: `merges` is an array-of-string key, so a
    // non-array is refused.
    const GgufMetadataEntry wrong_type{.key = "tokenizer.ggml.merges",
                                       .value = make_string("a b")};
    const std::span<const GgufMetadataEntry> wrong_entry{&wrong_type, 1};
    assert(table.load(wrong_entry, tokens, {}) == BpeMergeStatus::kUnexpectedType);

    // An empty array of the wrong element type is refused too: the reader keeps
    // the declaration, so there is no element that could reveal the wrong type.
    GgufValue empty_wrong_type;
    empty_wrong_type.type = GgufValueType::kArray;
    empty_wrong_type.element_type = GgufValueType::kUint32;
    const GgufMetadataEntry wrong_type_empty{.key = "tokenizer.ggml.merges",
                                             .value = empty_wrong_type};
    const std::span<const GgufMetadataEntry> wrong_empty_entry{&wrong_type_empty, 1};
    assert(table.load(wrong_empty_entry, tokens, {}) == BpeMergeStatus::kUnexpectedType);
    assert(table.empty());
}

// --- load_tokenizer integration: the accepted table is handed on through
// --- `out_merges`, and every refusal leaves it cleared (#160).

GgufMetadataEntry vocab_entry(const std::vector<GgufValue>& tokens) {
    return make_entry("tokenizer.ggml.tokens", make_string_array(tokens));
}

GgufMetadataEntry merges_entry(const std::vector<GgufValue>& merges) {
    return make_entry("tokenizer.ggml.merges", make_string_array(merges));
}

void test_load_tokenizer_integration() {
    const std::vector<GgufValue> tokens = hello_vocabulary();
    const std::vector<GgufValue> merges = hello_merges();
    const std::vector<GgufMetadataEntry> with_merges{vocab_entry(tokens), merges_entry(merges)};

    // A valid table succeeds and is handed on: the vocabulary loads and the
    // table applies to its own known answer.
    TokenizerVocabulary vocab;
    BpeMergeTable table;
    assert(load_tokenizer(with_merges, vocab, &table) == TokenizerStatus::kOk);
    assert(vocab.tokens.size() == tokens.size());
    assert(table.rules().size() == 4);
    std::vector<std::string_view> out;
    table.apply("hello", out);
    assert(out == std::vector<std::string_view>{"hello"});

    // The two-argument call still compiles and behaves as before: source
    // compatibility for existing callers.
    TokenizerVocabulary vocab_again;
    assert(load_tokenizer(with_merges, vocab_again) == TokenizerStatus::kOk);
    assert(vocab_again.tokens.size() == tokens.size());

    // An absent or empty table succeeds with a cleared `out_merges`.
    const std::vector<GgufMetadataEntry> without_merges{vocab_entry(tokens)};
    const std::vector<GgufMetadataEntry> empty_merges{vocab_entry(tokens),
                                                      merges_entry({})};
    assert(load_tokenizer(without_merges, vocab, &table) == TokenizerStatus::kOk);
    assert(table.empty());
    assert(load_tokenizer(empty_merges, vocab, &table) == TokenizerStatus::kOk);
    assert(table.empty());

    // A shape malformation is a bad file: refused as a malformed element, with
    // the vocabulary left empty and `out_merges` cleared. The merge vectors
    // outlive the entries that borrow their buffers.
    const std::vector<GgufValue> bad_shape_merges{make_string("hello")};
    const std::vector<GgufMetadataEntry> bad_shape{
        vocab_entry(tokens), merges_entry(bad_shape_merges)};
    assert(load_tokenizer(bad_shape, vocab, &table) == TokenizerStatus::kMalformedMergeElement);
    assert(std::string_view{
               tokenizer_status_error_code(TokenizerStatus::kMalformedMergeElement)} ==
           "OKK-TKN-MALFORMED");
    assert(vocab.tokens.empty());
    assert(table.empty());

    // A semantic refusal is reported with the merge-dependent code, and both
    // outputs are cleared: the vocabulary from the failed load and the table
    // from a prior success.
    table.apply("hello", out);
    assert(!out.empty());
    const std::vector<GgufValue> bad_semantics_merges{make_string("h z")};
    const std::vector<GgufMetadataEntry> bad_semantics{
        vocab_entry(tokens), merges_entry(bad_semantics_merges)};
    assert(load_tokenizer(bad_semantics, vocab, &table) == TokenizerStatus::kMergeDependent);
    assert(std::string_view{
               tokenizer_status_error_code(TokenizerStatus::kMergeDependent)} ==
           "OKK-TKN-MERGE-DEPENDENT");
    assert(vocab.tokens.empty());
    assert(table.empty());

    // A reload that fails *before* the merge block never leaves the previous
    // model's table behind: `out_merges` is cleared at entry, so a refusal
    // from an earlier check cannot strand stale rules on the caller.
    assert(load_tokenizer(with_merges, vocab, &table) == TokenizerStatus::kOk);
    assert(!table.empty());
    const std::vector<GgufMetadataEntry> merges_without_vocab{merges_entry(merges)};
    assert(load_tokenizer(merges_without_vocab, vocab, &table) ==
           TokenizerStatus::kMissingVocabulary);
    assert(vocab.tokens.empty());
    assert(table.empty());
}

} // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }
    test_status_names_and_codes();
    test_known_answer_hello();
    test_precedence_is_array_order();
    test_iterative_application();
    test_split_at_first_separator_only();
    test_shape_malformations();
    test_unresolvable_pieces();
    test_duplicate_pair();
    test_reserved_result_type();
    test_result_outside_vocabulary_is_allowed();
    test_empty_table_partitions_to_code_points();
    test_entries_overload();
    test_load_tokenizer_integration();
    return 0;
}