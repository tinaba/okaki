// Chat-template subset renderer tests (PR-026b, TF-02, design §7.3).
//
// The renderer's contract has the same shape as the parser's: everything the
// subset admits renders to a specific byte sequence, and everything the subset
// will not answer produces a specific status instead of a plausible guess.
//
// Three groups of tests carry the fail-closed claim, and each is written so that
// weakening the renderer turns it green for the wrong reason:
//
//   * The block-tail tests. A block that keeps its own statements but drops
//     whatever follows `{% endif %}` still looks right on a template that ends
//     with the block, so every block test has trailing content after the closer.
//   * The closed-context tests. A renderer that resolved a missing name to the
//     empty string would emit a prompt that looks fine; these assert the status.
//   * The ceiling tests. Each passes a `RenderLimits` narrower than the default,
//     so ignoring `max_output_bytes` fails instead of passing on a big buffer.
#include <cassert>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/chat_template.h"
#include "okaki/chat_template_render.h"

using okaki::loader::kTemplateMaxOutputBytes;
using okaki::loader::parse_chat_template;
using okaki::loader::render_chat_template;
using okaki::loader::render_status_error_code;
using okaki::loader::render_status_name;
using okaki::loader::RenderLimits;
using okaki::loader::RenderStatus;
using okaki::loader::TemplateAst;
using okaki::loader::TemplateContext;
using okaki::loader::TemplateExpr;
using okaki::loader::TemplateExprKind;
using okaki::loader::TemplateLimits;
using okaki::loader::TemplateStmtKind;
using okaki::loader::TemplateStatement;
using okaki::loader::TemplateStatus;
using okaki::loader::TemplateValue;

namespace {

// --- context -------------------------------------------------------------------

TemplateValue str(std::string text) {
    return TemplateValue::string(std::move(text));
}

std::pair<TemplateValue, TemplateValue> pair(TemplateValue key, TemplateValue value) {
    return {std::move(key), std::move(value)};
}

// The declared context variables, with values that let a template exercise all of
// them: a two-message conversation whose contents differ in shape, a two-tool
// list, and three tokens.
//
// `include_unk_token` drops one name on purpose. The parser admits every schema
// name, so a template may ask for `unk_token`; whether the *caller* carried it is
// the renderer's question, and this context answers no.
//
// `generation_prompt` flips the one boolean the templates branch on. Both are
// parameters rather than a follow-up `declare`, because `declare` refuses a
// duplicate name and a test that re-declared one would silently keep the old
// value.
TemplateContext standard_context(bool include_unk_token = true, bool generation_prompt = false) {
    TemplateContext context;
    context.declare("messages", TemplateValue::list(
                                   {TemplateValue::mapping({pair(str("role"), str("user")),
                                                            pair(str("content"), str("  hi  "))}),
                                    TemplateValue::mapping({pair(str("role"), str("assistant")),
                                                            pair(str("content"), str("Hello"))})}));
    context.declare("tools", TemplateValue::list({str("a"), str("b")}));
    context.declare("add_generation_prompt", TemplateValue::boolean(generation_prompt));
    context.declare("bos_token", str("<s>"));
    context.declare("eos_token", str("</s>"));
    if (include_unk_token) {
        context.declare("unk_token", str("<unk>"));
    }
    return context;
}

// The same closed context, with one declared name re-carried as text whose bytes
// and code points disagree.
//
// The names a template may name are a closed list — `kContextVariables` in
// chat_template_parse.cpp is the whole of it — so a test that wants a longer string
// cannot invent one. Re-declaring `messages[1].content` and `tools` keeps the
// schema untouched while still giving the tests values no byte-indexed renderer can
// handle by accident: the assistant's content is eight bytes of UTF-8 holding four
// code points (U+00E9 twice, then U+65E5 and U+65AC), and the tool list is one code
// point per element at two different widths.
//
// `declare` refuses a duplicate name, so the whole conversation is restated here
// rather than patched onto `standard_context()`.
TemplateContext wide_context() {
        TemplateContext context;
        context.declare("messages", TemplateValue::list(
                                       {TemplateValue::mapping({pair(str("role"), str("user")),
                                                                pair(str("content"), str("  hi  "))}),
                                        TemplateValue::mapping(
                                           {pair(str("role"), str("assistant")),
                                            pair(str("content"), str("\xc3\xa9\xc3\xa9\xe6\x97\xa5\xe6\x97\xa5"))})}));
        context.declare("tools", TemplateValue::list({str("\xc3\xa9"), str("\xe6\x97\xa5")}));
        context.declare("add_generation_prompt", TemplateValue::boolean(false));
        context.declare("bos_token", str("<s>"));
        context.declare("eos_token", str("</s>"));
        context.declare("unk_token", str("<unk>"));
        return context;
}

// --- rendering ----------------------------------------------------------------

// Parses for a test that renders the same AST more than once, or renders into a
// buffer it owns. A template that fails to parse is a mistake in this file rather
// than a result worth asserting: the parser's refusals belong to
// chat_template_parse_test.
TemplateAst parse_into(std::string_view source) {
    TemplateAst ast;
    assert(parse_chat_template(source, TemplateLimits{}, ast) == TemplateStatus::kOk);
    return ast;
}

std::string render(std::string_view source, const TemplateContext& context,
                   const RenderLimits& limits = RenderLimits{}) {
    std::string out;
    assert(render_chat_template(parse_into(source), context, limits, out) ==
           RenderStatus::kOk);
    return out;
}

// The status of a render, for the tests whose whole subject is the refusal.
RenderStatus status_of(std::string_view source, const TemplateContext& context,
                       const RenderLimits& limits = RenderLimits{}) {
    std::string out;
    return render_chat_template(parse_into(source), context, limits, out);
}

// --- accepted: scalars and text -----------------------------------------------

void test_text_and_scalars() {
    const TemplateContext context = standard_context();
    assert(render("plain text", context) == "plain text");
    assert(render("", context).empty());
    assert(render("{{ bos_token }}", context) == "<s>");
    assert(render("a{{ bos_token }}b", context) == "a<s>b");
    assert(render("{{ \"text\" }}", context) == "text");
    assert(render("{{ 42 }}", context) == "42");
    assert(render("{{ 0 }}", context) == "0");
    assert(render("{{ 1.5 }}", context) == "1.5");
    // A float renders in the shortest round-trip form, so 2.0 is "2" and not
    // "2.0": the subset has no formatting knob to decide otherwise.
    assert(render("{{ 2.0 }}", context) == "2");
    assert(render("{{ true }}", context) == "true");
    assert(render("{{ false }}", context) == "false");
    // Null has no representation in a prompt, and the subset says so: it emits
    // nothing rather than the word "null".
    assert(render("{{ null }}", context).empty());
}

// --- accepted: every expression kind ------------------------------------------

void test_every_expression_kind() {
    const TemplateContext context = standard_context();
    // kName
    assert(render("{{ unk_token }}", context) == "<unk>");
    // kString, kInteger, kFloat, kBoolean, kNull
    assert(render("{{ \"s\" }}", context) == "s");
    assert(render("{{ 7 }}", context) == "7");
    assert(render("{{ 0.5 }}", context) == "0.5");
    assert(render("{{ true }}", context) == "true");
    assert(render("{{ null }}", context).empty());
    // kList and kDict. Neither has a scalar rendering, so both are reachable only
    // through a filter or a subscript -- which is the subset's rule, and `tojson`
    // is the one path to a structure in the output.
    assert(render("{{ [\"a\", \"b\"] | length }}", context) == "2");
    assert(render("{{ {\"role\": \"user\"}.role }}", context) == "user");
    // kSubscript, in both forms the spec makes equivalent.
    assert(render("{{ messages[0].role }}", context) == "user");
    assert(render("{{ messages[1][\"content\"] }}", context) == "Hello");
    // kComparison
    assert(render("{{ 1 == 1 }}", context) == "true");
    assert(render("{{ 1 != 1 }}", context) == "false");
    // kMembership
    assert(render("{{ \"a\" in tools }}", context) == "true");
    // kBooleanOp
    assert(render("{{ true and false }}", context) == "false");
    assert(render("{{ true or false }}", context) == "true");
    // kConcat, over both operand classes
    assert(render("{{ bos_token + eos_token }}", context) == "<s></s>");
    assert(render("{{ ([\"a\"] + [\"b\"]) | length }}", context) == "2");
    // kConditional
    assert(render("{{ bos_token if true else eos_token }}", context) == "<s>");
    assert(render("{{ bos_token if false else eos_token }}", context) == "</s>");
    // kNot
    assert(render("{{ not true }}", context) == "false");
    // kFilter
    assert(render("{{ \" ABC \" | trim }}", context) == "ABC");
}

// --- accepted: statements -----------------------------------------------------

void test_if_selects_one_branch_and_keeps_the_tail() {
    const std::string block = "A{% if add_generation_prompt %}B{% else %}C{% endif %}D";
    assert(render(block, standard_context(true, true)) == "ABD");
    assert(render(block, standard_context()) == "ACD");

    // `{% elif %}` is chosen in source order, so a chain stops at the first branch
    // whose condition holds. `messages | length` is a boolean, which is the only
    // kind the subset lets a branch condition be.
    const std::string chain = "{% if add_generation_prompt %}first{% elif messages | length > 1 %}"
                              "second{% else %}third{% endif %}!";
    assert(render(chain, standard_context()) == "second!");
    assert(render(chain, standard_context(true, true)) == "first!");

    // With no branch matching and no `{% else %}` to fall through to, the block
    // emits nothing, which the subset says is not a failure.
    assert(render("{% if add_generation_prompt %}only{% endif %}", standard_context()).empty());
    assert(render("{% if add_generation_prompt %}only{% endif %}",
                  standard_context(true, true)) == "only");
}

void test_for_iterates_and_keeps_the_tail() {
    const TemplateContext context = standard_context();
    assert(render("{% for tool in tools %}{{ tool }};{% endfor %}", context) == "a;b;");
    // The regression these tests exist for: the body and the text after
    // `{% endfor %}` are both emitted, in order.
    assert(render("X{% for tool in tools %}{{ tool }}{% endfor %}Z", context) == "XabZ");
    // An empty iterable emits nothing at all, tail included. The context carries
    // the one name the template reads.
    TemplateContext no_tools;
    no_tools.declare("tools", TemplateValue::list({}));
    assert(render("X{% for tool in tools %}{{ tool }}{% endfor %}Z", no_tools) == "XZ");
    // A string is iterable, one character per pass.
    assert(render("{% for c in bos_token %}[{{ c }}]{% endfor %}", context) == "[<][s][>]");
    // Nested loops: the inner scope goes away when the inner loop ends, and the
    // outer binding is still there for the outer body.
    const std::string nested =
        "{% for message in messages %}{{ message.role }}{% for c in message.content | trim %}"
        "{{ c }}{% endfor %}|{% endfor %}";
    assert(render(nested, context) == "userhi|assistantHello|");
}

// --- accepted: filters --------------------------------------------------------

void test_every_filter() {
    const TemplateContext context = standard_context();
    // trim strips ASCII whitespace at the ends only.
    assert(render("{{ messages[0].content | trim }}", context) == "hi");
    assert(render("{{ messages[0].content | trim | trim }}", context) == "hi");
    // length counts elements or characters; nothing else has a length.
    assert(render("{{ tools | length }}", context) == "2");
    assert(render("{{ messages | length }}", context) == "2");
    assert(render("{{ messages[1].content | length }}", context) == "5");
    // first and last work on a list and on a string.
    assert(render("{{ tools | first }}", context) == "a");
    assert(render("{{ tools | last }}", context) == "b");
    assert(render("{{ bos_token | first }}", context) == "<");
    assert(render("{{ bos_token | last }}", context) == ">");
    // join takes a separator and refuses a list it cannot render as text.
    assert(render("{{ tools | join(\", \") }}", context) == "a, b");
    assert(render("{{ [] | join(\"-\") }}", context).empty());
    // Case folding is ASCII-only, so a non-ASCII byte passes through untouched.
    assert(render("{{ messages[1].content | lower }}", context) == "hello");
    assert(render("{{ messages[1].content | upper }}", context) == "HELLO");
    // replace covers every non-overlapping occurrence.
    assert(render("{{ messages[1].content | replace(\"l\", \"L\") }}", context) == "HeLLo");
    assert(render("{{ messages[1].content | replace(\"l\", \"\") }}", context) == "Heo");
    assert(render("{{ messages[1].content | replace(\"zz\", \"!\") }}", context) == "Hello");
    // int and float are identity for their own kind and a strict decimal parse
    // otherwise, so a prefix or a trailing space is refused rather than trusted.
    assert(render("{{ 5 | int }}", context) == "5");
    assert(render("{{ \"-12\" | int }}", context) == "-12");
    assert(render("{{ 2.5 | float }}", context) == "2.5");
    assert(render("{{ \"2.5\" | float }}", context) == "2.5");
    // tojson is the only path to a structure in the output.
    assert(render("{{ tools | tojson }}", context) == "[\"a\",\"b\"]");
}

void test_tojson_is_byte_exact() {
    const TemplateContext context = standard_context();
    // Insertion order is part of a mapping, so the document is reproducible.
    assert(render("{{ {\"b\": 1, \"a\": 2} | tojson }}", context) == "{\"b\":1,\"a\":2}");
    // Nesting, and the escape beyond quote and backslash that the spec names.
    assert(render("{{ {\"n\": [true, false, null]} | tojson }}", context) == "{\"n\":[true,false,null]}");

    TemplateContext exotic;
    exotic.declare("tools", TemplateValue::list({str("a\nb"), str("a/b"), str("\xc3\xa9")}));
    // The 0xC3 0xA9 pair is one code point, U+00E9, and the spec asks for \uXXXX
    // per code point rather than per byte. A forward slash is not escaped.
    assert(render("{{ tools | tojson }}", exotic) == "[\"a\\nb\",\"a/b\",\"\\u00e9\"]");
}

void test_string_escapes_are_decoded() {
    const TemplateContext context = standard_context();
    // The parser keeps the source span with the escapes intact, so decoding is the
    // renderer's job. Each expected value is written with the real byte.
    assert(render("{{ \"a\\nb\" }}", context) == "a\nb");
    assert(render("{{ \"a\\tb\" }}", context) == "a\tb");
    assert(render("{{ \"a\\rb\" }}", context) == "a\rb");
    assert(render("{{ \"a\\\\b\" }}", context) == "a\\b");
    assert(render("{{ 'a\\'b' }}", context) == "a'b");
    assert(render("{{ \"a\\\"b\" }}", context) == "a\"b");
}

void test_boolean_operators_short_circuit() {
    const TemplateContext context = standard_context(false);
    // The unselected operand is never evaluated, so its absence cannot fail the
    // render. A renderer that evaluated both sides would report kUnknownName here.
    assert(render("{{ false and unk_token }}", context) == "false");
    assert(render("{{ true or unk_token }}", context) == "true");
    assert(status_of("{{ true and unk_token }}", context) == RenderStatus::kUnknownName);
    assert(status_of("{{ false or unk_token }}", context) == RenderStatus::kUnknownName);
    // The subset requires a boolean, so a non-empty string is not coerced to one.
    assert(status_of("{{ bos_token and true }}", context) == RenderStatus::kTypeMismatch);
}

// --- refusals -----------------------------------------------------------------

void test_context_is_closed() {
    // A name the context does not carry is an error, never an empty string.
    const TemplateContext partial = standard_context(false);
    assert(status_of("{{ unk_token }}", partial) == RenderStatus::kUnknownName);
    assert(status_of("{{ unk_token | length }}", partial) == RenderStatus::kUnknownName);
    assert(status_of("{% for x in unk_token %}{{ x }}{% endfor %}", partial) == RenderStatus::kUnknownName);

    // A subscript whose key the mapping does not hold. The subset requires the
    // error rather than an empty-string substitution.
    const TemplateContext context = standard_context();
    assert(status_of("{{ messages[0].missing }}", context) == RenderStatus::kMissingKey);
    assert(status_of("{{ messages[0][\"missing\"] }}", context) == RenderStatus::kMissingKey);
    // A list index past the end is the same condition: the key is not there.
    assert(status_of("{{ messages[9] }}", context) == RenderStatus::kMissingKey);
}

void test_not_iterable() {
    const TemplateContext context = standard_context();
    // Only a list and a string are iterable in the subset.
    assert(status_of("{% for x in add_generation_prompt %}{{ x }}{% endfor %}", context) ==
           RenderStatus::kNotIterable);
    assert(status_of("{% for x in messages[0] %}{{ x }}{% endfor %}", context) ==
           RenderStatus::kNotIterable);
    assert(status_of("{% for x in 1 %}{{ x }}{% endfor %}", context) == RenderStatus::kNotIterable);
}

void test_shadowing_a_context_name_is_refused() {
    // The parser admits this template, because `messages` is a declared context
    // variable. Binding it to the loop would put two different values behind one
    // name, which is what the closed-context rule exists to prevent.
    const TemplateContext context = standard_context();
    assert(status_of("{% for messages in tools %}{{ messages }}{% endfor %}", context) ==
           RenderStatus::kShadowedName);
}

void test_malformed_operand_combinations() {
    const TemplateContext context = standard_context();
    // A list or a mapping has no scalar rendering.
    assert(status_of("{{ messages }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ messages[0] }}", context) == RenderStatus::kTypeMismatch);
    // `+` concatenates strings and lists; numeric arithmetic is not in the subset.
    assert(status_of("{{ 1 + 2 }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ bos_token + 1 }}", context) == RenderStatus::kTypeMismatch);
    // Comparisons only order strings and numbers.
    assert(status_of("{{ tools < messages }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ bos_token < 1 }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ add_generation_prompt < true }}", context) == RenderStatus::kTypeMismatch);
    // A non-boolean where the subset requires a boolean.
    assert(status_of("{% if bos_token %}x{% endif %}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ not bos_token }}", context) == RenderStatus::kTypeMismatch);
    // Filter operand refusals, which the parser cannot check because it never
    // sees the values.
    assert(status_of("{{ messages | trim }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ add_generation_prompt | length }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ messages | first }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ [] | first }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"\" | last }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ tools | join(1) }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ messages | join(\"-\") }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ 1 | replace(\"a\", \"b\") }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"1.5\" | int }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"12 \" | int }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"12abc\" | int }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"\" | float }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ true | int }}", context) == RenderStatus::kTypeMismatch);
    // `std::from_chars` accepts a leading `+` for integers and `inf` / `nan` for
    // floats. Neither spelling is in the subset, and a float with neither a
    // rendering nor an ordering cannot be written as a literal either, so both are
    // refused rather than parsed.
    assert(status_of("{{ \"+12\" | int }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"inf\" | float }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"nan\" | float }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"1_000\" | float }}", context) == RenderStatus::kTypeMismatch);
}

// A decimal the subset can write is the one it parses: see
// `schema/templates/jinja-subset.yaml` `supported.filters`.
void test_decimal_syntax_is_the_subsets() {
    const TemplateContext context = standard_context();
    // A sign is part of the accepted spelling, and so is a fractional part written
    // with nothing before the point.
    assert(render("{{ \"-12\" | int }}", context) == "-12");
    assert(render("{{ \"-0.5\" | float }}", context) == "-0.5");
    assert(render("{{ \".5\" | float }}", context) == "0.5");
    assert(render("{{ \"0\" | int }}", context) == "0");
    // Leading zeros place a digit rather than adding one, so they change neither
    // the value nor the count of significant digits. A parser that divided the run
    // by ten to the power of its own leading zeros would answer 0.12 for "0012".
    assert(render("{{ \"0012\" | float }}", context) == "12");
    assert(render("{{ \"007.5\" | float }}", context) == "7.5");
    assert(render("{{ \"00.50\" | float }}", context) == "0.5");
    // The same value spelled with zeros on both sides of the point. Compared
    // against another rendering rather than a literal: which of fixed and
    // scientific notation the shortest round-trip form uses is not fixed.
    assert(render("{{ \"0000.0001\" | float }}", context) == render("{{ \"0.0001\" | float }}", context));
    // A sign or a point on its own is not a decimal, however little else the
    // accepted spelling allows.
    assert(status_of("{{ \".\" | float }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"-.5\" | int }}", context) == RenderStatus::kTypeMismatch);
    // A leading `+` is not: `std::from_chars` accepts it for integers, and the
    // subset has no literal that spells it.
    assert(status_of("{{ \"+12\" | float }}", context) == RenderStatus::kTypeMismatch);
    // The signed bounds parse exactly. The negative bound's magnitude is one past
    // the positive bound's, so a parse that accumulated the magnitude before
    // applying the sign would overflow on a value that fits.
    assert(render("{{ \"9223372036854775807\" | int }}", context) == "9223372036854775807");
    assert(render("{{ \"-9223372036854775808\" | int }}", context) == "-9223372036854775808");
    // One past either bound is a range refusal, not a saturation that would
    // compare equal to a real value.
    assert(status_of("{{ \"9223372036854775808\" | int }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"-9223372036854775809\" | int }}", context) ==
           RenderStatus::kTypeMismatch);
    // No digits at all is not a number read as zero.
    assert(status_of("{{ \"\" | int }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"-\" | int }}", context) == RenderStatus::kTypeMismatch);
    // The filter and the literal grammar convert a decimal with the same one-shot
    // parse, so a spelling that needs the full width of a double lands on the same
    // value by both routes; converting the two sides by different routes would
    // round them to two different doubles.
    assert(render("{{ (\"1.0000000000000003\" | float) == 1.0000000000000003 }}", context) ==
           "true");
    // Extra digits round, exactly as the literal grammar's do; they do not make a
    // valid spelling malformed.
    assert(render("{{ \"1.00000000000000000\" | float }}", context) == "1");
    assert(render("{{ \"1.\" | float }}", context) == "1");
}

void test_ordering_and_equality_semantics() {
    const TemplateContext context = standard_context();
    // An integer and a float are not like operands: `supported.expressions.
    // comparison` in schema/templates/jinja-subset.yaml compares like operands
    // only, so `2 == 2.0` is a render error rather than a coercion. Asserting the
    // refusal rather than the answer is what keeps a widening reintroduction from
    // passing here on a template that happens to agree.
    assert(status_of("{{ 2 == 2.0 }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ 2 != 2.0 }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ 1 < 2.0 }}", context) == RenderStatus::kTypeMismatch);
    // Two integers of the same kind compare exactly, including the ones past a
    // double's 53-bit mantissa, where widening would make two distinct integers
    // equal.
    assert(render("{{ 2 == 2 }}", context) == "true");
    assert(render("{{ 9007199254740993 == 9007199254740992 }}", context) == "false");
    assert(render("{{ 9007199254740993 > 9007199254740992 }}", context) == "true");
    // The same refusal reaches membership, where the operands are a list element and
    // a value rather than two literals. Membership settles equality itself, and the
    // subset has no rule for equality across kinds, so `1 in [1.0]` is refused
    // rather than answered from a widening that `==` does not have.
    assert(status_of("{{ 1 in [1.0] }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ 1.0 in [1] }}", context) == RenderStatus::kTypeMismatch);
    // Strings order by bytes.
    assert(render("{{ bos_token < eos_token }}", context) == "false");
    assert(render("{{ bos_token > eos_token }}", context) == "true");
    // Null equals null. `null` and `false` are different operand types, and the
    // subset refuses a comparison across them rather than invent a coercion.
    assert(render("{{ null == null }}", context) == "true");
    assert(status_of("{{ null == false }}", context) == RenderStatus::kTypeMismatch);
    // Mappings compare by insertion-ordered pairs, so equality does not depend on
    // a hash seed.
    assert(render("{{ {\"a\": 1} == {\"a\": 1} }}", context) == "true");
    assert(render("{{ {\"a\": 1, \"b\": 2} == {\"b\": 2, \"a\": 1} }}", context) == "false");
    // Membership is a substring test for a string and an element test for a list.
    assert(render("{{ \"s\" in bos_token }}", context) == "true");
    assert(render("{{ \"z\" in bos_token }}", context) == "false");
    assert(render("{{ \"s\" not in tools }}", context) == "true");
    assert(render("{{ 1 in [1, 2] }}", context) == "true");
    // Membership settles equality the same way `==` does, so it keeps the integer
    // exactness too: a widened compare would find either of these two integers in a
    // list holding the other.
    assert(render("{{ 9007199254740993 in [9007199254740992] }}", context) == "false");
    assert(render("{{ 9007199254740993 in [9007199254740993] }}", context) == "true");
    // A same-kind match answers membership wherever it sits in the list, so the
    // scan is order-independent; only a miss over unlike kinds is refused, because
    // only a miss leans on every element having been comparable.
    assert(render("{{ 1 in [1, \"other\"] }}", context) == "true");
    assert(render("{{ 1 in [\"other\", 1] }}", context) == "true");
    assert(render("{{ 1 not in [1, \"other\"] }}", context) == "false");
    assert(render("{{ 1 not in [\"other\", 1] }}", context) == "false");
    assert(status_of("{{ 2 in [\"other\", 1] }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ 2 not in [\"other\", 1] }}", context) == RenderStatus::kTypeMismatch);
}

// --- accepted: strings are sequences of code points ---------------------------

void test_string_filters_count_code_points() {
    const TemplateContext standard = standard_context();
    const TemplateContext wide = wide_context();
    // The assistant's content is eight bytes of UTF-8 holding four code points:
    // U+00E9 twice, then U+65E5 twice. The count is the code points, which is what
    // makes this a test and not an ASCII restatement.
    assert(render("{{ messages[1].content | length }}", wide) == "4");
    // Two ASCII characters give the count a second reading that no byte counting can
    // fake in the same direction.
    assert(render("{{ messages[1].content | length }}", standard) == "5");
    // `first` and `last` yield one code point, not one byte. A renderer that sliced
    // a byte here would emit a broken sequence rather than a wrong-looking string:
    // the second byte of the leading U+00E9, and the third byte of the trailing
    // U+65E5, are both continuation bytes with no meaning of their own.
    assert(render("{{ messages[1].content | first }}", wide) == "\xc3\xa9");
    assert(render("{{ messages[1].content | last }}", wide) == "\xe6\x97\xa5");
    assert(render("{{ bos_token | first }}", standard) == "<");
    assert(render("{{ bos_token | last }}", standard) == ">");
    // `join` over a list of multi-byte strings is unaffected: it joins whole values.
    assert(render("{{ tools | join(\",\") }}", wide) == "\xc3\xa9,\xe6\x97\xa5");
    // `{% for %}` binds one code point per pass, so four passes over that content are
    // four iterations rather than the eight its byte length would give. Written in
    // escapes because the point is the exact bytes, and an editor that normalises the
    // encoding would otherwise change what this asserts.
    assert(render("{% for c in messages[1].content %}[{{ c }}]{% endfor %}", wide) ==
           "[\xc3\xa9][\xc3\xa9][\xe6\x97\xa5][\xe6\x97\xa5]");
}

void test_empty_and_invalid_text_diverge() {
    const TemplateContext context = standard_context();
    // An empty string is valid text holding zero code points, so `length` answers
    // 0 and a loop over it runs zero passes. Neither is the refusal that invalid
    // bytes get: zero code points and no code-point reading are different answers.
    assert(render("{{ \"\" | length }}", context) == "0");
    assert(render("X{% for c in \"\" %}x{% endfor %}Z", context) == "XZ");
    // `first` and `last` still refuse an empty input, which has no first code
    // point to yield.
    assert(status_of("{{ \"\" | first }}", context) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ \"\" | last }}", context) == RenderStatus::kTypeMismatch);
    // A declared value whose bytes are not UTF-8 has no code-point reading, so it
    // is refused wherever code points are the unit, rather than read as zero of
    // them. 0xFF is not a lead byte of any length.
    TemplateContext broken;
    broken.declare("bos_token", str("\xff"));
    assert(status_of("{{ bos_token | length }}", broken) == RenderStatus::kTypeMismatch);
    assert(status_of("{{ bos_token | first }}", broken) == RenderStatus::kTypeMismatch);
    assert(status_of("{% for c in bos_token %}{{ c }}{% endfor %}", broken) ==
           RenderStatus::kTypeMismatch);
}

// --- ceilings -----------------------------------------------------------------

void test_output_ceiling_fires() {
    const TemplateContext context = standard_context();
    RenderLimits exact;
    exact.max_output_bytes = 6;
    // Two "<s>" appends reach exactly six bytes, which is allowed: the ceiling is
    // an upper bound, not a one-past-the-end.
    assert(render("{{ bos_token }}{{ bos_token }}", context, exact) == "<s><s>");
    // A seventh byte is refused.
    RenderLimits one_short;
    one_short.max_output_bytes = 5;
    assert(status_of("{{ bos_token }}{{ bos_token }}", context, one_short) ==
           RenderStatus::kOutputTooLarge);
    // A zero ceiling refuses any output at all, and an empty template still
    // succeeds because it emits nothing to bound.
    RenderLimits none;
    none.max_output_bytes = 0;
    assert(status_of("{{ bos_token }}", context, none) == RenderStatus::kOutputTooLarge);
    assert(render("", context, none).empty());
    // A default-constructed `RenderLimits` is the spec's provisional ceiling.
    assert(RenderLimits{}.max_output_bytes == kTemplateMaxOutputBytes);
}

// --- ceilings on values, not just on the document -----------------------------

void test_expanding_operations_are_metered() {
    const TemplateContext context = standard_context();
    const TemplateContext wide = wide_context();
    // Every assertion here is refused with the default ceiling, which is the
    // ceiling a caller that never configures one gets.
    //
    // `replace` grows the subject by five bytes per hit. The result the filter
    // builds is what would be metered: a renderer that only checked what `append_text`
    // eventually copies allocates the whole expansion and refuses afterwards.
    RenderLimits room;
    room.max_output_bytes = 4;
    assert(status_of("{{ bos_token | replace(\"<\", \"XXXXX\") }}", context, room) ==
           RenderStatus::kOutputTooLarge);
    // The same template fits when the room does, so the refusal above is the ceiling
    // and not an operand problem.
    RenderLimits enough;
    enough.max_output_bytes = 12;
    assert(render("{{ bos_token | replace(\"<\", \"XXXXX\") }}", context, enough) == "XXXXXs>");
    // `tojson` escapes each non-ASCII code point into six bytes, so a subject that
    // fits the ceiling can serialise to several times its own size. Eight bytes of
    // content become twenty-six: four escapes plus the two quotes.
    RenderLimits narrow;
    narrow.max_output_bytes = 8;
    assert(status_of("{{ messages[1].content | tojson }}", wide, narrow) ==
           RenderStatus::kOutputTooLarge);
    // Exactly twenty-six bytes fits, on the same reading `append_text` gives the
    // document ceiling.
    RenderLimits wider;
    wider.max_output_bytes = 26;
    assert(render("{{ messages[1].content | tojson }}", wide, wider) ==
           "\"\\u00e9\\u00e9\\u65e5\\u65e5\"");
    // `+` builds a value larger than either operand, so it is metered too.
    RenderLimits tight;
    tight.max_output_bytes = 4;
    assert(status_of("{{ bos_token + eos_token }}", context, tight) ==
           RenderStatus::kOutputTooLarge);
}

void test_intermediate_values_are_not_metered_as_output() {
    const TemplateContext context = standard_context();
    // `max_output_bytes` bounds the document that reaches the model, not the
    // values an expression builds on the way there: this emits one byte, however
    // little room its two-element list needed.
    RenderLimits one;
    one.max_output_bytes = 1;
    assert(render("{{ ([\"a\"] + [\"b\"]) | length }}", context, one) == "2");
    // A condition's intermediates are never emitted at all.
    assert(render("{% if (\"aa\" + \"bb\") == \"aabb\" %}y{% endif %}", context, one) == "y");
    // A composed expression that fits exactly after a prefix fits...
    RenderLimits exact;
    exact.max_output_bytes = 7;
    assert(render("prefix{{ ([\"a\"] + [\"b\"]) | length }}", context, exact) == "prefix2");
    // ...and one byte less refuses the emitted byte, not the intermediates.
    RenderLimits short_one;
    short_one.max_output_bytes = 6;
    assert(status_of("prefix{{ ([\"a\"] + [\"b\"]) | length }}", context, short_one) ==
           RenderStatus::kOutputTooLarge);
    // What is built as the emitted result itself is still refused for the size it
    // asked for, whether the concatenation or a filter builds it.
    assert(status_of("{{ \"aa\" + \"bb\" }}", context, one) == RenderStatus::kOutputTooLarge);
    assert(status_of("{{ [\"aa\", \"bb\"] | join(\"-\") }}", context, one) ==
           RenderStatus::kOutputTooLarge);
}

void test_conditional_arm_is_metered_as_output() {
    const TemplateContext context = standard_context();
    // The selected arm of a conditional is the value `{{ ... }}` emits, so what
    // it builds is metered against the room actually left — here one byte after
    // the prefix — and refused before the four-byte copy is made.
    RenderLimits one_left;
    one_left.max_output_bytes = 7;
    assert(status_of("prefix{{ (\"aa\" + \"bb\") if true else \"\" }}", context, one_left) ==
           RenderStatus::kOutputTooLarge);
    assert(status_of("prefix{{ ([\"aa\", \"bb\"] | join(\"-\")) if true else \"\" }}", context,
                     one_left) == RenderStatus::kOutputTooLarge);
    // The same arms fit when the room does.
    RenderLimits fits;
    fits.max_output_bytes = 10;
    assert(render("prefix{{ (\"aa\" + \"bb\") if true else \"\" }}", context, fits) ==
           "prefixaabb");
    RenderLimits joined;
    joined.max_output_bytes = 11;
    assert(render("prefix{{ ([\"aa\", \"bb\"] | join(\"-\")) if true else \"\" }}", context,
                  joined) == "prefixaa-bb");
    // A condition never flows to output, so a reduced intermediate inside it is
    // not metered: one byte of room is enough for the one byte the arm emits.
    RenderLimits one;
    one.max_output_bytes = 1;
    assert(render("{{ \"y\" if ((\"aa\" + \"bb\") | length) == 4 else \"n\" }}", context, one) ==
           "y");
    // Nor does the arm's marking leak into an operand a later operation reduces:
    // a conditional that is itself a filter subject stays an intermediate.
    assert(render("{{ ((\"aa\" + \"bb\") if true else \"\") | length }}", context, one) == "4");
}

void test_failure_leaves_the_callers_buffer_alone() {
    // `unk_token` is the name this context deliberately does not carry, which is
    // what makes the first render fail.
    const TemplateContext context = standard_context(/*include_unk_token=*/false,
                                                     /*generation_prompt=*/true);
    std::string out = "keep";
    // The `{{ bos_token }}` before the failure would have been appended. A
    // partially rendered prompt is not a prompt, so the buffer goes back to the
    // length the caller handed in rather than being truncated by a guess.
    assert(render_chat_template(parse_into("{{ bos_token }}{{ unk_token }}"), context,
                                RenderLimits{}, out) == RenderStatus::kUnknownName);
    assert(out == "keep");

    // Appending is the documented behaviour, so a second render into the caller's
    // buffer follows the first result rather than replacing it. Two different
    // templates, so that the order is observable.
    out.clear();
    const TemplateAst prompt = parse_into("{% if add_generation_prompt %}1{% else %}0{% endif %}");
    const TemplateAst token = parse_into("{{ bos_token }}");
    assert(render_chat_template(prompt, context, RenderLimits{}, out) == RenderStatus::kOk);
    assert(render_chat_template(token, context, RenderLimits{}, out) == RenderStatus::kOk);
    assert(out == "1<s>");

    // The ceiling is measured against the whole buffer, because the bound that
    // matters is the size of the document that reaches the model.
    out = "12345";
    RenderLimits tight;
    tight.max_output_bytes = 8;
    assert(render_chat_template(parse_into("{{ bos_token }}"), context, tight, out) ==
           RenderStatus::kOk);
    assert(out == "12345<s>");
    assert(render_chat_template(parse_into("{{ bos_token }}"), context, tight, out) ==
           RenderStatus::kOutputTooLarge);
    assert(out == "12345<s>");

    // The refusal is about the buffer, not about what this render would add. `tight`
    // sits exactly on the ceiling of the 8-byte buffer above, which admits an empty
    // render; one byte below it does not, and then even a template that emits nothing
    // is refused, because the ceiling describes the document that reaches the model
    // rather than the contribution of one render.
    RenderLimits past;
    past.max_output_bytes = 7;
    assert(render_chat_template(parse_into("{% if add_generation_prompt %}{% endif %}"), context,
                                past, out) == RenderStatus::kOutputTooLarge);
    assert(out == "12345<s>");
}

// --- a hand-built AST ---------------------------------------------------------

// The parser never produces these. That is the point: the renderer documents its
// depth counter and its escape handling as covering an AST that never went
// through the parser, and no parsed template can reach either path, because the
// parser refuses an unknown escape and bounds nesting itself.
void test_hand_built_ast_is_bounded() {
    // A chain of `not` nodes over a boolean leaf. The renderer's own depth bound
    // is what stops it; `TemplateLimits::depth` never sees this AST.
    auto deep_chain = [](std::uint32_t nesting) {
        TemplateAst ast;
        TemplateExpr leaf;
        leaf.kind = TemplateExprKind::kBoolean;
        leaf.boolean = true;
        ast.expressions.push_back(leaf);
        for (std::uint32_t level = 1; level <= nesting; ++level) {
            TemplateExpr node;
            node.kind = TemplateExprKind::kNot;
            node.children_begin = static_cast<std::uint32_t>(ast.children.size());
            ast.children.push_back(level - 1);
            node.children_count = 1;
            ast.expressions.push_back(node);
        }
        TemplateStatement statement;
        statement.kind = TemplateStmtKind::kOutput;
        statement.expression = static_cast<std::uint32_t>(ast.expressions.size() - 1);
        ast.statements.push_back(statement);
        return ast;
    };

    const TemplateContext context = standard_context();
    std::string out;
    // Twenty negations of `true` is `true`, and well inside both bounds.
    assert(render_chat_template(deep_chain(20), context, RenderLimits{}, out) == RenderStatus::kOk);
    assert(out == "true");

    // Past the renderer's bound the render is refused rather than crashing.
    out.clear();
    assert(render_chat_template(deep_chain(200), context, RenderLimits{}, out) == RenderStatus::kTooDeep);
    assert(out.empty());

    // An escape the subset has no rule for. The decoder refuses it rather than
    // passing the byte through, so a hand-built AST cannot smuggle in a literal
    // the parser would have rejected.
    TemplateAst escaped;
    TemplateExpr node;
    node.kind = TemplateExprKind::kString;
    node.text = R"(a\qb)";
    escaped.expressions.push_back(node);
    TemplateStatement statement;
    statement.kind = TemplateStmtKind::kOutput;
    statement.expression = 0;
    escaped.statements.push_back(statement);
    out.clear();
    assert(render_chat_template(escaped, context, RenderLimits{}, out) == RenderStatus::kBadStringEscape);
    assert(out.empty());
}

// --- status surface -----------------------------------------------------------

void test_status_surface_is_total() {
    constexpr RenderStatus every[] = {
        RenderStatus::kOk,
        RenderStatus::kUnknownName,
        RenderStatus::kMissingKey,
        RenderStatus::kNotIterable,
        RenderStatus::kShadowedName,
        RenderStatus::kTypeMismatch,
        RenderStatus::kOutputTooLarge,
        RenderStatus::kTooDeep,
        RenderStatus::kBadStringEscape,
    };
    for (const RenderStatus status : every) {
        const char* name = render_status_name(status);
        assert(name != nullptr);
        assert(name[0] != '\0');
        if (status == RenderStatus::kOk) {
            assert(render_status_error_code(status) == nullptr);
        } else {
            const char* code = render_status_error_code(status);
            assert(code != nullptr);
            assert(code[0] != '\0');
        }
    }
    // The mapping the header documents. Two of these follow the parser's mapping
    // for the same condition, which is what makes one construct report one way
    // whichever half of the pair found it.
    assert(std::string_view(render_status_name(RenderStatus::kUnknownName)) == "unknown_name");
    assert(std::string_view(render_status_error_code(RenderStatus::kUnknownName)) == "OKK-TPL-UNSUPPORTED");
    assert(std::string_view(render_status_error_code(RenderStatus::kBadStringEscape)) == "OKK-TPL-UNSUPPORTED");
    assert(std::string_view(render_status_error_code(RenderStatus::kOutputTooLarge)) == "OKK-TPL-LIMIT");
    assert(std::string_view(render_status_error_code(RenderStatus::kTooDeep)) == "OKK-TPL-LIMIT");
    assert(std::string_view(render_status_error_code(RenderStatus::kTypeMismatch)) == "OKK-TPL-MALFORMED");
    // A value outside the enum is not representable, but reporting it must not be
    // worse than a guess.
    assert(std::string_view(render_status_name(static_cast<RenderStatus>(200))) == "unknown");
}

// --- end to end ---------------------------------------------------------------

void test_realistic_chat_template() {
    // The shape a Llama-style template has: a per-message loop, then a tail that
    // only appears when the caller asked for the generation prompt. The tail is
    // also the regression guard for the block-frame bug this suite was written
    // against, so both the loop body and what follows `{% endif %}` are asserted.
    const std::string source =
        "{% for message in messages %}{{ message.role }}: {{ message.content | trim }}\n"
        "{% endfor %}{% if add_generation_prompt %}assistant:{% endif %}";
    assert(render(source, standard_context()) == "user: hi\nassistant: Hello\n");
    assert(render(source, standard_context(true, true)) == "user: hi\nassistant: Hello\nassistant:");

    const std::string tool_source =
        "{% if tools | length > 0 %}tools={{ tools | join(\",\") }}{% else %}no tools{% endif %}"
        "{{ bos_token }}{{ tools | first }}";
    assert(render(tool_source, standard_context()) == "tools=a,b<s>a");
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    test_text_and_scalars();
    test_every_expression_kind();
    test_if_selects_one_branch_and_keeps_the_tail();
    test_for_iterates_and_keeps_the_tail();
    test_every_filter();
    test_tojson_is_byte_exact();
    test_string_escapes_are_decoded();
    test_string_filters_count_code_points();
    test_empty_and_invalid_text_diverge();
    test_boolean_operators_short_circuit();
    test_ordering_and_equality_semantics();
    test_context_is_closed();
    test_not_iterable();
    test_shadowing_a_context_name_is_refused();
    test_malformed_operand_combinations();
    test_decimal_syntax_is_the_subsets();
    test_output_ceiling_fires();
    test_expanding_operations_are_metered();
    test_intermediate_values_are_not_metered_as_output();
    test_conditional_arm_is_metered_as_output();
    test_failure_leaves_the_callers_buffer_alone();
    test_hand_built_ast_is_bounded();
    test_status_surface_is_total();
    test_realistic_chat_template();

    return 0;
}
