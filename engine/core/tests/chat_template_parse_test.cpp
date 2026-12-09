// Chat-template subset parser tests (PR-026b, TF-02, design §7.3).
//
// Two things are under test and they pull in opposite directions. Every
// construct in schema/templates/jinja-subset.yaml has to parse, and everything
// outside it has to be refused with a specific status rather than approximated.
// The ceiling tests are the ones that matter most for the fail-closed claim:
// each one is written so that removing the ceiling turns it green for the wrong
// reason, i.e. a template that would parse successfully if nothing bounded it.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/chat_template.h"

using okaki::loader::kNoTemplateExpr;
using okaki::loader::kTemplateMaxStatements;
using okaki::loader::parse_chat_template;
using okaki::loader::template_status_error_code;
using okaki::loader::template_status_name;
using okaki::loader::TemplateAst;
using okaki::loader::TemplateBinOp;
using okaki::loader::TemplateBranch;
using okaki::loader::TemplateExpr;
using okaki::loader::TemplateExprKind;
using okaki::loader::TemplateLimits;
using okaki::loader::TemplateStmtKind;
using okaki::loader::TemplateStatus;
using okaki::loader::TemplateStatement;

namespace {

// Parses with the spec's ceilings and returns only the status. Most rejection
// tests do not care about the AST.
TemplateStatus parse(std::string_view source) {
    TemplateAst ast;
    return parse_chat_template(source, TemplateLimits{}, ast);
}

TemplateStatus parse(std::string_view source, const TemplateLimits& limits) {
    TemplateAst ast;
    return parse_chat_template(source, limits, ast);
}

// The n-th child of a node. Children live in their own arena, so this is the
// only way a test reaches an operand.
const TemplateExpr& child(const TemplateAst& ast, const TemplateExpr& node, std::uint32_t index) {
    return ast.expressions[ast.children[node.children_begin + index]];
}

const TemplateStatement& at(const TemplateAst& ast, std::size_t index) {
    return ast.statements[index];
}

// --- accepted: statements -----------------------------------------------------

void test_expression_tag() {
    TemplateAst ast;
    assert(parse_chat_template("Hello {{ messages }}!", TemplateLimits{}, ast) == TemplateStatus::kOk);
    assert(ast.statements.size() == 3u);
    assert(at(ast, 0).kind == TemplateStmtKind::kText);
    assert(at(ast, 0).text == "Hello ");
    assert(at(ast, 1).kind == TemplateStmtKind::kOutput);
    const TemplateExpr& subject = ast.expressions[at(ast, 1).expression];
    assert(subject.kind == TemplateExprKind::kName);
    assert(subject.text == "messages");
    assert(at(ast, 2).kind == TemplateStmtKind::kText);
    assert(at(ast, 2).text == "!");
}

void test_comment_emits_nothing() {
    TemplateAst ast;
    assert(parse_chat_template("a{# note #}b", TemplateLimits{}, ast) == TemplateStatus::kOk);
    assert(ast.statements.size() == 2u);
    assert(at(ast, 0).text == "a");
    assert(at(ast, 1).text == "b");

    // A comment is the whole template: nothing at all is emitted.
    assert(parse("{# only #}") == TemplateStatus::kOk);
    TemplateAst empty;
    assert(parse_chat_template("{# only #}", TemplateLimits{}, empty) == TemplateStatus::kOk);
    assert(empty.statements.empty());
    assert(empty.expressions.empty());
}

// The AST is flat: one statement vector, and a body is the span written between
// the block's tags. This is what keeps nothing in a template recursive.
void test_block_bodies_are_flat_ranges() {
    TemplateAst ast;
    const std::string source = "{% if messages %}A{% for m in messages %}B{% endfor %}C{% endif %}";
    assert(parse_chat_template(source, TemplateLimits{}, ast) == TemplateStatus::kOk);

    assert(ast.statements.size() == 5u);
    assert(at(ast, 0).kind == TemplateStmtKind::kIf);
    // An `if` describes its bodies only through `branches`.
    assert(at(ast, 0).body_begin == 0u);
    assert(at(ast, 0).body_count == 0u);
    assert(at(ast, 0).branches.size() == 1u);
    assert(at(ast, 0).branches[0].body_begin == 1u);
    assert(at(ast, 0).branches[0].body_count == 4u);  // "A", the for, "B", "C"
    assert(at(ast, 1).kind == TemplateStmtKind::kText);
    assert(at(ast, 1).text == "A");

    // The nested for block is an ordinary statement inside the if body, so its
    // own body range is a subrange of the parent's.
    assert(at(ast, 2).kind == TemplateStmtKind::kFor);
    assert(at(ast, 2).loop_variable == "m");
    assert(at(ast, 2).body_begin == 3u);
    assert(at(ast, 2).body_count == 1u);
    assert(at(ast, 3).kind == TemplateStmtKind::kText);
    assert(at(ast, 3).text == "B");
    assert(at(ast, 4).kind == TemplateStmtKind::kText);
    assert(at(ast, 4).text == "C");
}

void test_if_branches_in_source_order() {
    TemplateAst ast;
    const std::string source =
        "{% if add_generation_prompt %}A{% elif tools %}B{% else %}C{% endif %}";
    assert(parse_chat_template(source, TemplateLimits{}, ast) == TemplateStatus::kOk);
    // The if and its three branch bodies: nothing else is emitted.
    assert(ast.statements.size() == 4u);
    assert(at(ast, 0).kind == TemplateStmtKind::kIf);

    const TemplateStatement& block = at(ast, 0);
    assert(block.branches.size() == 3u);
    assert(block.branches[0].condition != kNoTemplateExpr);
    assert(block.branches[0].body_begin == 1u);
    assert(block.branches[0].body_count == 1u);
    assert(block.branches[1].condition != kNoTemplateExpr);
    assert(block.branches[1].body_begin == 2u);
    assert(block.branches[1].body_count == 1u);
    assert(block.branches[2].body_begin == 3u);
    assert(block.branches[2].body_count == 1u);

    // The trailing else has no condition to evaluate, which is how the renderer
    // tells it apart from an elif without a sentinel value in the AST.
    TemplateAst trailing;
    const std::string else_source = "{% if add_generation_prompt %}A{% else %}B{% endif %}";
    assert(parse_chat_template(else_source, TemplateLimits{}, trailing) == TemplateStatus::kOk);
    assert(at(trailing, 0).branches.size() == 2u);
    assert(at(trailing, 0).branches[0].condition != kNoTemplateExpr);
    assert(at(trailing, 0).branches[1].condition == kNoTemplateExpr);
}

// --- accepted: expressions ----------------------------------------------------

void test_name_and_literal_expressions() {
    struct Case {
        std::string_view source;
        TemplateExprKind kind;
    };
    const Case cases[] = {
        {"{{ messages }}", TemplateExprKind::kName},
        {R"({{ "text" }})", TemplateExprKind::kString},
        {"{{ 42 }}", TemplateExprKind::kInteger},
        {"{{ -7 }}", TemplateExprKind::kInteger},
        {"{{ 1.5 }}", TemplateExprKind::kFloat},
        {"{{ true }}", TemplateExprKind::kBoolean},
        {"{{ false }}", TemplateExprKind::kBoolean},
        {"{{ null }}", TemplateExprKind::kNull},
    };
    for (const Case& item : cases) {
        TemplateAst ast;
        assert(parse_chat_template(item.source, TemplateLimits{}, ast) == TemplateStatus::kOk);
        assert(ast.statements.size() == 1u);
        assert(ast.expressions[at(ast, 0).expression].kind == item.kind);
    }

    TemplateAst numbers;
    assert(parse_chat_template("{{ -7 }}", TemplateLimits{}, numbers) == TemplateStatus::kOk);
    assert(numbers.expressions[0].integer == -7);
    assert(parse_chat_template("{{ 1.5 }}", TemplateLimits{}, numbers) == TemplateStatus::kOk);
    assert(numbers.expressions[0].real == 1.5);
}

void test_subscript_and_attribute_are_equivalent() {
    // The spec makes `value.name` a subscript with a literal key, so the AST
    // must not carry two different lookup shapes.
    TemplateAst indexed;
    assert(parse_chat_template("{{ messages[0] }}", TemplateLimits{}, indexed) == TemplateStatus::kOk);
    const TemplateExpr& via_index = indexed.expressions[indexed.statements[0].expression];
    assert(via_index.kind == TemplateExprKind::kSubscript);
    assert(via_index.children_count == 2u);
    assert(child(indexed, via_index, 0).kind == TemplateExprKind::kName);

    TemplateAst attributed;
    assert(parse_chat_template("{{ messages.role }}", TemplateLimits{}, attributed) == TemplateStatus::kOk);
    const TemplateExpr& via_name = attributed.expressions[attributed.statements[0].expression];
    assert(via_name.kind == TemplateExprKind::kSubscript);
    assert(child(attributed, via_name, 1).kind == TemplateExprKind::kString);
    assert(child(attributed, via_name, 1).text == "role");

    TemplateAst chained;
    assert(parse_chat_template(
               "{{ messages[0].content }}", TemplateLimits{}, chained) == TemplateStatus::kOk);
    const TemplateExpr& outer = chained.expressions[chained.statements[0].expression];
    assert(outer.kind == TemplateExprKind::kSubscript);
    assert(child(chained, outer, 0).kind == TemplateExprKind::kSubscript);
}

void test_container_literals() {
    TemplateAst ast;
    const std::string source = R"({{ ["a", 'b', 3] }})";
    assert(parse_chat_template(source, TemplateLimits{}, ast) == TemplateStatus::kOk);
    const TemplateExpr& list = ast.expressions[ast.statements[0].expression];
    assert(list.kind == TemplateExprKind::kList);
    assert(list.children_count == 3u);
    assert(child(ast, list, 0).kind == TemplateExprKind::kString);
    assert(child(ast, list, 1).kind == TemplateExprKind::kString);
    assert(child(ast, list, 2).kind == TemplateExprKind::kInteger);

    TemplateAst empty_list;
    assert(parse_chat_template("{{ [] }}", TemplateLimits{}, empty_list) == TemplateStatus::kOk);
    assert(empty_list.expressions[0].kind == TemplateExprKind::kList);
    assert(empty_list.expressions[0].children_count == 0u);

    TemplateAst dict;
    const std::string dict_source = R"({{ {"role": "user", "n": 1} }})";
    assert(parse_chat_template(dict_source, TemplateLimits{}, dict) == TemplateStatus::kOk);
    const TemplateExpr& mapping = dict.expressions[dict.statements[0].expression];
    assert(mapping.kind == TemplateExprKind::kDict);
    assert(mapping.children_count == 4u);
    assert(child(dict, mapping, 0).text == "role");
    assert(child(dict, mapping, 1).kind == TemplateExprKind::kString);
    assert(child(dict, mapping, 2).text == "n");
    assert(child(dict, mapping, 3).kind == TemplateExprKind::kInteger);
}

void test_operators() {
    struct Case {
        std::string_view source;
        TemplateExprKind kind;
        TemplateBinOp op;
    };
    // Every operand is a declared context variable: an undeclared name is a
    // refusal, so `a == b` would never reach the operator node.
    const Case cases[] = {
        {"{{ messages == tools }}", TemplateExprKind::kComparison, TemplateBinOp::kEqual},
        {"{{ messages != tools }}", TemplateExprKind::kComparison, TemplateBinOp::kNotEqual},
        {"{{ messages < tools }}", TemplateExprKind::kComparison, TemplateBinOp::kLess},
        {"{{ messages <= tools }}", TemplateExprKind::kComparison, TemplateBinOp::kLessEqual},
        {"{{ messages > tools }}", TemplateExprKind::kComparison, TemplateBinOp::kGreater},
        {"{{ messages >= tools }}", TemplateExprKind::kComparison, TemplateBinOp::kGreaterEqual},
        {"{{ messages in tools }}", TemplateExprKind::kMembership, TemplateBinOp::kIn},
        {"{{ messages not in tools }}", TemplateExprKind::kMembership, TemplateBinOp::kNotIn},
        {"{{ messages and tools }}", TemplateExprKind::kBooleanOp, TemplateBinOp::kAnd},
        {"{{ messages or tools }}", TemplateExprKind::kBooleanOp, TemplateBinOp::kOr},
        {"{{ messages + tools }}", TemplateExprKind::kConcat, TemplateBinOp::kConcat},
    };
    for (const Case& item : cases) {
        TemplateAst ast;
        assert(parse_chat_template(item.source, TemplateLimits{}, ast) == TemplateStatus::kOk);
        const TemplateExpr& node = ast.expressions[ast.statements[0].expression];
        assert(node.kind == item.kind);
        assert(node.op == item.op);
        assert(node.children_count == 2u);
    }

    TemplateAst nots;
    assert(parse_chat_template("{{ not add_generation_prompt }}", TemplateLimits{}, nots) ==
           TemplateStatus::kOk);
    const TemplateExpr& negated = nots.expressions[nots.statements[0].expression];
    assert(negated.kind == TemplateExprKind::kNot);
    assert(negated.children_count == 1u);
    assert(child(nots, negated, 0).kind == TemplateExprKind::kName);

    TemplateAst conditional;
    const std::string source = "{{ bos_token if add_generation_prompt else eos_token }}";
    assert(parse_chat_template(source, TemplateLimits{}, conditional) == TemplateStatus::kOk);
    const TemplateExpr& node = conditional.expressions[conditional.statements[0].expression];
    assert(node.kind == TemplateExprKind::kConditional);
    assert(node.children_count == 3u);
    assert(child(conditional, node, 0).kind == TemplateExprKind::kName);
    assert(child(conditional, node, 1).kind == TemplateExprKind::kName);
    assert(child(conditional, node, 2).kind == TemplateExprKind::kName);

    // Grouping is not a node: it only changes what the inner parse sees.
    TemplateAst grouped;
    assert(parse_chat_template("{{ (messages) }}", TemplateLimits{}, grouped) == TemplateStatus::kOk);
    assert(grouped.expressions[0].kind == TemplateExprKind::kName);

    // `+` binds looser than a filter, so the filter is on the right operand.
    TemplateAst precedence;
    assert(parse_chat_template(R"({{ "a" + "b" | upper }})", TemplateLimits{}, precedence) ==
           TemplateStatus::kOk);
    const TemplateExpr& concat = precedence.expressions[precedence.statements[0].expression];
    assert(concat.kind == TemplateExprKind::kConcat);
    assert(child(precedence, concat, 1).kind == TemplateExprKind::kFilter);
}

void test_string_escapes() {
    // A literal keeps its source span with the escapes intact, so the renderer
    // decodes what the parser proved decodable. Writing the expected value with
    // `\\` here is the point: it is the byte sequence in the template.
    TemplateAst ast;
    const std::string source = R"({{ "line\nnext\ttab\"q\\s" }})";
    assert(parse_chat_template(source, TemplateLimits{}, ast) == TemplateStatus::kOk);
    assert(ast.expressions[0].kind == TemplateExprKind::kString);
    assert(ast.expressions[0].text == "line\\nnext\\ttab\\\"q\\\\s");

    TemplateAst plain;
    const std::string plain_source = R"({{ "plain" }})";
    assert(parse_chat_template(plain_source, TemplateLimits{}, plain) == TemplateStatus::kOk);
    assert(plain.expressions[0].text == "plain");

    // Two literals in one template, each borrowing its own span: the second must
    // not disturb the first, because nothing is copied or reallocated.
    TemplateAst both;
    const std::string pair_source = R"({{ "a\nb" }}{{ 'c' }})";
    assert(parse_chat_template(pair_source, TemplateLimits{}, both) == TemplateStatus::kOk);
    assert(both.statements.size() == 2u);
    assert(both.expressions[both.statements[0].expression].text == "a\\nb");
    assert(both.expressions[both.statements[1].expression].text == "c");
}

void test_every_supported_filter() {
    const std::string_view sources[] = {
        "{{ messages | trim }}",
        "{{ messages | length }}",
        "{{ messages | first }}",
        "{{ messages | last }}",
        R"({{ messages | join(", ") }})",
        "{{ messages | lower }}",
        "{{ messages | upper }}",
        R"({{ messages | replace("a", "b") }})",
        "{{ messages | int }}",
        "{{ messages | float }}",
        "{{ messages | tojson }}",
    };
    for (const std::string_view source : sources) {
        TemplateAst ast;
        assert(parse_chat_template(source, TemplateLimits{}, ast) == TemplateStatus::kOk);
        const TemplateExpr& node = ast.expressions[ast.statements[0].expression];
        assert(node.kind == TemplateExprKind::kFilter);
        assert(node.children_count >= 1u);
        assert(child(ast, node, 0).kind == TemplateExprKind::kName);
    }

    // Filters chain, and each link is its own node.
    TemplateAst chained;
    assert(parse_chat_template("{{ messages | trim | length }}", TemplateLimits{}, chained) ==
           TemplateStatus::kOk);
    const TemplateExpr& outer = chained.expressions[chained.statements[0].expression];
    assert(outer.kind == TemplateExprKind::kFilter);
    assert(outer.text == "length");
    assert(child(chained, outer, 0).kind == TemplateExprKind::kFilter);
    assert(child(chained, child(chained, outer, 0), 0).kind == TemplateExprKind::kName);

    // The arity is part of the allowlist, so an argument-less call is checked.
    assert(parse("{{ messages | join }}") == TemplateStatus::kUnsupportedFilter);
    assert(parse(R"({{ messages | join(",", ",") }})") == TemplateStatus::kUnsupportedFilter);
    assert(parse(R"({{ messages | replace("a") }})") == TemplateStatus::kUnsupportedFilter);
    assert(parse(R"({{ messages | replace("a", "b", "c") }})") == TemplateStatus::kUnsupportedFilter);
    assert(parse(R"({{ messages | join(sep=",") }})") == TemplateStatus::kUnsupportedFilter);
}

void test_whitespace_control_resolves_at_parse_time() {
    // `{{- ... -}}` trims the literal text on both sides, so the AST carries the
    // trimmed runs and no strip flags for the renderer to re-apply.
    TemplateAst before;
    assert(parse_chat_template("text   {{- messages }}", TemplateLimits{}, before) ==
           TemplateStatus::kOk);
    assert(before.statements.size() == 2u);
    assert(before.statements[0].text == "text");

    TemplateAst after;
    assert(parse_chat_template("{{ messages -}}   more", TemplateLimits{}, after) ==
           TemplateStatus::kOk);
    assert(after.statements.size() == 2u);
    assert(after.statements[1].text == "more");

    // Whitespace that is entirely removed leaves no empty text statement behind.
    TemplateAst collapsed;
    assert(parse_chat_template("a{{- messages -}}c", TemplateLimits{}, collapsed) ==
           TemplateStatus::kOk);
    assert(collapsed.statements.size() == 3u);
    assert(collapsed.statements[0].text == "a");
    assert(collapsed.statements[2].text == "c");

    // The same hyphens work on statement and comment tags.
    TemplateAst block;
    assert(parse_chat_template("a  {%- if messages -%}  b  {%- endif -%}  c",
                               TemplateLimits{}, block) == TemplateStatus::kOk);
    assert(block.statements.size() == 4u);
    assert(block.statements[0].text == "a");
    assert(block.statements[1].kind == TemplateStmtKind::kIf);
    assert(block.statements[2].text == "b");
    assert(block.statements[3].text == "c");

    TemplateAst comment;
    assert(parse_chat_template("a  {#- note -#}  b", TemplateLimits{}, comment) ==
           TemplateStatus::kOk);
    assert(comment.statements.size() == 2u);
    assert(comment.statements[0].text == "a");
    assert(comment.statements[1].text == "b");

    // Without the hyphens the whitespace is literal and must survive.
    TemplateAst literal;
    assert(parse_chat_template("a   {{ messages }}   b", TemplateLimits{}, literal) ==
           TemplateStatus::kOk);
    assert(literal.statements.size() == 3u);
    assert(literal.statements[0].text == "a   ");
    assert(literal.statements[2].text == "   b");
}

// --- rejected: statements outside the subset ---------------------------------

void test_unsupported_statements_are_refused() {
    const std::string_view sources[] = {
        "{% macro g() %}{% endmacro %}",
        "{% call g() %}{% endcall %}",
        "{% include \"other.jinja\" %}",
        "{% import \"other.jinja\" as o %}",
        "{% from \"other.jinja\" import x %}",
        "{% extends \"base.jinja\" %}",
        "{% block body %}{% endblock %}",
        "{% set role = \"user\" %}",
        "{% set role %}x{% endset %}",
        "{% filter upper %}x{% endfilter %}",
        "{% with role = \"user\" %}x{% endwith %}",
        "{% raw %}{{ messages }}{% endraw %}",
        "{% autoescape true %}{% endautoescape %}",
        "{% namespace ns %}{% endnamespace %}",
        "{% do messages.append(1) %}",
        "{% break %}",
        "{% continue %}",
        "{% for m in messages recursive %}{% endfor %}",
        "{% endblock %}",
        "{% %}",
    };
    for (const std::string_view source : sources) {
        assert(parse(source) == TemplateStatus::kUnsupportedStatement);
    }
    // `{%` with nothing after it never reaches the statement keyword table; the tag
    // itself is the defect.
    assert(parse("{%") == TemplateStatus::kUnterminatedTag);
}

// --- rejected: expressions ----------------------------------------------------

void test_unsupported_expressions_are_refused() {
    // MSVC reports C4129 for an unknown escape even inside a raw string, so this
    // one source is spelled with a plain literal.
    const std::string bad_escape = "{{ \"bad\\qescape\" }}";
    const std::string_view sources[] = {
        "{{ messages.append(1) }}",     // method_call
        "{{ 1 - 2 }}",                  // numeric_arithmetic
        "{{ 2 * 3 }}",                  //
        "{{ 6 / 3 }}",                  //
        "{{ 6 % 3 }}",                  //
        "{{ a < b < c }}",              // chained_comparison
        "{{ messages[1:2] }}",          // slicing
        "{{ {**messages} }}",           // dict_spread
        "{{ [*, messages] }}",          // star_args
        "{{ (x := 1) }}",               // walrus
        "{{ messages | select(\"x\") }}",  // lambda / higher-order filter
        "{{ messages trailing }}",      // trailing content in the tag
        "{{ }}",                        // empty
        "{{{",                          // unterminated tag
        "{{ \"unterminated }}",         // unterminated string
        "{{ 1. }}",                     // bad number
        "{{ 99999999999999999999999 }}",  // integer overflow
        bad_escape,                     // unknown escape
        "{{ messages: 1 }}",            // not an expression
    };
    for (const std::string_view source : sources) {
        const TemplateStatus status = parse(source);
        assert(status != TemplateStatus::kOk);
        assert(template_status_error_code(status) != nullptr);
    }

    // The specific statuses, so an operator is told what went wrong.
    assert(parse("{{ messages.append(1) }}") == TemplateStatus::kUnsupportedExpression);
    assert(parse("{{ 1 - 2 }}") == TemplateStatus::kUnsupportedExpression);
    assert(parse("{{ messages < tools < messages }}") == TemplateStatus::kUnsupportedExpression);
    assert(parse("{{ messages[1:2] }}") == TemplateStatus::kUnsupportedExpression);
    assert(parse("{{ {**messages} }}") == TemplateStatus::kBadDictKey);
    assert(parse(bad_escape) == TemplateStatus::kBadStringEscape);
    assert(parse("{{ }}") == TemplateStatus::kEmptyExpression);
    assert(parse("{{ 1. }}") == TemplateStatus::kBadNumberLiteral);
    assert(parse("{{{") == TemplateStatus::kUnterminatedTag);
    assert(parse(R"({{ "unterminated }})") == TemplateStatus::kUnterminatedString);
}

void test_dict_keys_must_be_literal_strings() {
    assert(parse(R"({{ {role: "user"} }})") == TemplateStatus::kBadDictKey);
    assert(parse(R"({{ {1: "user"} }})") == TemplateStatus::kBadDictKey);
    assert(parse(R"({{ {messages: 1} }})") == TemplateStatus::kBadDictKey);
}

void test_for_targets_must_be_one_identifier() {
    assert(parse("{% for a, b in messages %}{% endfor %}") == TemplateStatus::kBadForTarget);
    assert(parse("{% for in messages %}{% endfor %}") == TemplateStatus::kBadForTarget);
    assert(parse("{% for m messages %}{% endfor %}") == TemplateStatus::kBadForTarget);
    assert(parse("{% for %}{% endfor %}") == TemplateStatus::kBadForTarget);
    assert(parse("{% for m in %}{% endfor %}") == TemplateStatus::kEmptyExpression);
    assert(parse("{% if %}{% endif %}") == TemplateStatus::kEmptyExpression);
}

// --- rejected: names ----------------------------------------------------------

void test_names_outside_the_context_are_refused() {
    // All three rejected name categories in the spec -- undeclared names, engine
    // builtins, and loop position -- are one mechanism: the name is not a
    // context variable and not a loop binding.
    const std::string_view sources[] = {
        "{{ undeclared }}",
        "{{ range(10) }}",
        "{{ dict() }}",
        "{{ self }}",
        "{{ debugger }}",
        "{{ environment }}",
        "{% for m in messages %}{{ loop.index }}{% endfor %}",
        "{% for m in messages %}{{ loop.first }}{% endfor %}",
        "{{ message.role }}",
    };
    for (const std::string_view source : sources) {
        assert(parse(source) == TemplateStatus::kUnsupportedName);
    }
}

// The loop variable is bound inside the body only, which is what makes both
// directions of that rule true rather than a general "names are free" policy.
void test_loop_variable_scope() {
    assert(parse("{% for m in messages %}{{ m }}{% endfor %}") == TemplateStatus::kOk);
    assert(parse("{% for m in messages %}{{ m.role }}{% endfor %}") == TemplateStatus::kOk);
    assert(parse("{% for m in messages %}{% endfor %}{{ m }}") == TemplateStatus::kUnsupportedName);
    // The iterable is parsed before the binding exists, so a self-reference is
    // an undeclared name rather than a recursive binding.
    assert(parse("{% for m in m %}{% endfor %}") == TemplateStatus::kUnsupportedName);
    // A nested for binds its own variable alongside the outer one.
    assert(parse("{% for m in messages %}{% for t in tools %}{{ m }}{{ t }}{% endfor %}{% endfor %}") ==
           TemplateStatus::kOk);
}

void test_unbalanced_and_unexpected_statements() {
    assert(parse("{% if messages %}open") == TemplateStatus::kUnbalancedStatement);
    assert(parse("{% for m in messages %}open") == TemplateStatus::kUnbalancedStatement);
    assert(parse("{% if messages %}{% for m in tools %}x") == TemplateStatus::kUnbalancedStatement);
    assert(parse("{% endif %}") == TemplateStatus::kUnexpectedStatement);
    assert(parse("{% endfor %}") == TemplateStatus::kUnexpectedStatement);
    assert(parse("{% else %}") == TemplateStatus::kUnexpectedStatement);
    assert(parse("{% elif messages %}") == TemplateStatus::kUnexpectedStatement);
    // A mismatched closer is unexpected, not unbalanced.
    assert(parse("{% if messages %}x{% endfor %}") == TemplateStatus::kUnexpectedStatement);
    assert(parse("{% for m in messages %}x{% endif %}") == TemplateStatus::kUnexpectedStatement);
}

// --- rejected: filters and filters outside the allowlist ---------------------

void test_unsupported_filters_are_refused() {
    const std::string_view sources[] = {
        "{{ messages | sort }}",
        "{{ messages | map(\"x\") }}",
        "{{ messages | items }}",
        "{{ messages | format }}",
        "{{ messages | sum }}",
        "{{ messages | safe }}",
        "{{ messages | escape }}",
        "{{ messages | e }}",
        "{{ messages | nope }}",
    };
    for (const std::string_view source : sources) {
        assert(parse(source) == TemplateStatus::kUnsupportedFilter);
    }
}

// --- regressions: one shape per fail-closed surface ---------------------------

// A `{%-` trims the literal run that ends at it, and that run is not necessarily
// the last statement in the AST: when a block closed in between, trimming the
// last statement would rewrite a statement the block no longer owns and leave a
// branch body range reaching outside its own block.
void test_strip_marker_trims_only_its_own_run() {
    TemplateAst ast;
    const std::string source = "{% if messages %}x {% endif %}{%- if tools %}y{% endif %}";
    assert(parse_chat_template(source, TemplateLimits{}, ast) == TemplateStatus::kOk);
    assert(ast.statements.size() == 4u);
    assert(at(ast, 0).kind == TemplateStmtKind::kIf);
    assert(at(ast, 0).branches.size() == 1u);
    // The first block keeps its body: the second tag's hyphen does not reach it.
    assert(at(ast, 0).branches[0].body_begin == 1u);
    assert(at(ast, 0).branches[0].body_count == 1u);
    assert(at(ast, 1).kind == TemplateStmtKind::kText);
    assert(at(ast, 1).text == "x ");
    assert(at(ast, 2).kind == TemplateStmtKind::kIf);
    assert(at(ast, 3).kind == TemplateStmtKind::kText);
    assert(at(ast, 3).text == "y");

    // The reported shape: an output tag whose `{%-` follows a closed block whose
    // body is one space. The hyphen belongs to the empty run after `{% endif %}`,
    // so the block body is not trimmed at all, and the output tag is pushed after
    // the block closed rather than being rewritten into it.
    TemplateAst output;
    assert(parse_chat_template("{% if messages %} {% endif %}{{- bos_token }}", TemplateLimits{},
                               output) == TemplateStatus::kOk);
    assert(output.statements.size() == 3u);
    assert(at(output, 0).kind == TemplateStmtKind::kIf);
    assert(at(output, 0).branches[0].body_begin == 1u);
    assert(at(output, 0).branches[0].body_count == 1u);
    assert(at(output, 1).kind == TemplateStmtKind::kText);
    assert(at(output, 1).text == " ");
    assert(at(output, 2).kind == TemplateStmtKind::kOutput);
    assert(output.expressions[at(output, 2).expression].text == "bos_token");

    // A whitespace-only run that a strip marker empties is not a statement at
    // all, so it spends no slot of the statement ceiling: these are exactly
    // three statements, not three plus the run that was trimmed away.
    const TemplateLimits tight{.statements = 3};
    TemplateAst stripped;
    assert(parse_chat_template("a {{ messages }}   {{- tools }}", tight, stripped) ==
           TemplateStatus::kOk);
    assert(stripped.statements.size() == 3u);
    assert(stripped.statements[0].text == "a ");
    assert(stripped.statements[1].kind == TemplateStmtKind::kOutput);
    assert(stripped.statements[2].kind == TemplateStmtKind::kOutput);
    assert(stripped.expressions[at(stripped, 2).expression].text == "tools");
}

// `a if b` is not a conditional: the spec's `conditional` has three operands, and
// the parse has to say so instead of returning the sentinel under kOk, which
// would leave a statement whose expression slot indexes nothing.
void test_conditional_without_else_is_refused() {
    assert(parse("{{ messages if tools }}") == TemplateStatus::kUnsupportedExpression);
    assert(parse("{{ messages if tools else null }}") == TemplateStatus::kOk);
    // A block condition is the other caller that stores an expression index, so
    // the same refusal has to reach it.
    assert(parse("{% if messages if tools %}x{% endif %}") ==
           TemplateStatus::kUnsupportedExpression);
}

// A subscript key and a filter argument are whole expressions, so both descend the
// same depth ceiling. Neither used to count, which made `limits.depth` bypassable
// by a template with no block nesting at all.
void test_subscript_and_filter_arguments_descend_the_ceiling() {
    std::string subscripted = "{{ ";
    for (int i = 0; i < 40; ++i) {
        subscripted += "messages[";
    }
    subscripted += "messages";
    for (int i = 0; i < 40; ++i) {
        subscripted += "]";
    }
    subscripted += " }}";
    assert(parse(subscripted) == TemplateStatus::kTooDeep);

    std::string filtered = "{{ ";
    for (int i = 0; i < 40; ++i) {
        filtered += "messages | join(";
    }
    filtered += "messages";
    for (int i = 0; i < 40; ++i) {
        filtered += ")";
    }
    filtered += " }}";
    assert(parse(filtered) == TemplateStatus::kTooDeep);

    // Two levels sit inside the ceiling, so these are bounds and not a refusal of
    // the two forms.
    assert(parse(R"({{ messages | join(messages | join("a")) }})") == TemplateStatus::kOk);
    assert(parse("{{ messages[messages[0]] }}") == TemplateStatus::kOk);
}

// A `}` inside a dict literal is not the tag's delimiter, so a nested dict can be
// filtered without the tag ending in the middle of it.
void test_nested_dict_literal_does_not_end_the_tag() {
    TemplateAst ast;
    const std::string source = R"({{ {"a": {"b": 1}} | tojson }})";
    assert(parse_chat_template(source, TemplateLimits{}, ast) == TemplateStatus::kOk);
    assert(ast.statements.size() == 1u);
    const TemplateExpr& filter = ast.expressions[at(ast, 0).expression];
    assert(filter.kind == TemplateExprKind::kFilter);
    assert(filter.text == "tojson");
    const TemplateExpr& outer = child(ast, filter, 0);
    assert(outer.kind == TemplateExprKind::kDict);
    const TemplateExpr& inner = child(ast, outer, 1);
    assert(inner.kind == TemplateExprKind::kDict);
    assert(child(ast, inner, 0).kind == TemplateExprKind::kString);

    // A brace inside a string is still just a character, and a dict literal whose
    // closing brace really is missing is still reported.
    assert(parse(R"({{ "}}" }})") == TemplateStatus::kOk);
    assert(parse(R"({{ {"a": 1} }})") == TemplateStatus::kOk);
    assert(parse(R"({{ {"a": 1 }})") != TemplateStatus::kOk);
}

// `{% else %}`, `{% endif %}` and `{% endfor %}` take no argument, so trailing
// content is a rejection: reading `{% else if cond %}` as `{% else %}` would
// quietly add a branch that always runs.
void test_block_closers_take_no_trailing_content() {
    assert(parse("{% if messages %}a{% else if tools %}b{% endif %}") ==
           TemplateStatus::kUnsupportedExpression);
    assert(parse("{% if messages %}a{% endif extra %}") == TemplateStatus::kUnsupportedExpression);
    assert(parse("{% for m in messages %}a{% endfor extra %}") ==
           TemplateStatus::kUnsupportedExpression);
    // The accepted forms are unchanged.
    assert(parse("{% if messages %}a{% else %}b{% endif %}") == TemplateStatus::kOk);
    assert(parse("{% for m in messages %}a{% endfor %}") == TemplateStatus::kOk);
}

// An `{% else %}` closes the branch chain, so an `{% elif %}` or a second
// `{% else %}` after it would be a branch that can never be taken.
void test_branches_after_else_are_refused() {
    assert(parse("{% if messages %}a{% else %}b{% else %}c{% endif %}") ==
           TemplateStatus::kUnexpectedStatement);
    assert(parse("{% if messages %}a{% else %}b{% elif tools %}c{% endif %}") ==
           TemplateStatus::kUnexpectedStatement);
    // One `{% elif %}` chain ending in `{% else %}` is still accepted.
    assert(parse("{% if messages %}a{% elif tools %}b{% else %}c{% endif %}") ==
           TemplateStatus::kOk);
}

// `not` after an operand is only ever the start of `not in`; the prefix operator is
// handled one level up, so a bare `not` has to be refused instead of dropped.
void test_not_without_in_is_refused() {
    assert(parse("{{ messages not }}") == TemplateStatus::kUnsupportedExpression);
    assert(parse("{{ messages not add_generation_prompt }}") ==
           TemplateStatus::kUnsupportedExpression);
    assert(parse("{{ messages not in tools }}") == TemplateStatus::kOk);
    assert(parse("{% if not messages %}x{% endif %}") == TemplateStatus::kOk);
}

// Whitespace is not significant between the tokens of an expression, which is how
// `+` and `|` already behave. A dot with no attribute after it stays trailing
// content rather than being dropped.
void test_postfix_whitespace_is_not_significant() {
    TemplateAst ast;
    assert(parse_chat_template("{{ messages [0] }}", TemplateLimits{}, ast) ==
           TemplateStatus::kOk);
    assert(ast.expressions[at(ast, 0).expression].kind == TemplateExprKind::kSubscript);

    TemplateAst dotted;
    assert(parse_chat_template("{% for m in messages %}{{ m . content }}{% endfor %}",
                               TemplateLimits{}, dotted) == TemplateStatus::kOk);
    const TemplateExpr& attribute = dotted.expressions[at(dotted, 1).expression];
    assert(attribute.kind == TemplateExprKind::kSubscript);
    assert(child(dotted, attribute, 1).kind == TemplateExprKind::kString);
    assert(child(dotted, attribute, 1).text == "content");

    // Both operators spaced in the same expression.
    TemplateAst combined;
    assert(parse_chat_template("{{ messages [0] . content }}", TemplateLimits{}, combined) ==
           TemplateStatus::kOk);
    const TemplateExpr& spaced_attribute = combined.expressions[at(combined, 0).expression];
    assert(spaced_attribute.kind == TemplateExprKind::kSubscript);
    assert(child(combined, spaced_attribute, 1).kind == TemplateExprKind::kString);
    assert(child(combined, spaced_attribute, 1).text == "content");

    assert(parse("{{ messages. }}") == TemplateStatus::kUnsupportedExpression);
    assert(parse("{{ messages . }}") == TemplateStatus::kUnsupportedExpression);
    assert(parse("{{ messages [0 }}") != TemplateStatus::kOk);
}

// --- the ceilings -------------------------------------------------------------

// Each of these three tests passes only because a ceiling exists: with the
// ceiling gone the template parses, and the assertion fails.

void test_depth_ceiling_fires() {
    // Sixteen is the spec's ceiling, so seventeen nested blocks are out.
    std::string deep;
    for (int i = 0; i < 17; ++i) {
        deep += "{% if messages %}";
    }
    deep += "x";
    for (int i = 0; i < 17; ++i) {
        deep += "{% endif %}";
    }
    assert(parse(deep) == TemplateStatus::kTooDeep);

    // The same template one level shallower is accepted, so the ceiling is a
    // bound and not a blanket refusal.
    std::string at_limit;
    for (int i = 0; i < 16; ++i) {
        at_limit += "{% if messages %}";
    }
    at_limit += "x";
    for (int i = 0; i < 16; ++i) {
        at_limit += "{% endif %}";
    }
    assert(parse(at_limit) == TemplateStatus::kOk);

    // Expression nesting is bounded by the same ceiling, and this is the one
    // that stops the parser's own recursion: with the check gone, twenty levels
    // of parentheses recurse twenty frames instead of failing.
    std::string nested = "{{ ";
    for (int i = 0; i < 40; ++i) {
        nested += "(";
    }
    nested += "messages";
    for (int i = 0; i < 40; ++i) {
        nested += ")";
    }
    nested += " }}";
    assert(parse(nested) == TemplateStatus::kTooDeep);

    // A caller-supplied limit is what a test uses to prove the ceiling fires
    // without building a large template.
    const TemplateLimits tight{.depth = 2};
    assert(parse("{{ (((messages))) }}", tight) == TemplateStatus::kTooDeep);
    assert(parse("{{ ((messages)) }}", tight) == TemplateStatus::kOk);
}

void test_statement_ceiling_fires() {
    // The ceiling counts statements, not bytes: a ceiling of two accepts exactly
    // two, because the check runs before the push.
    const TemplateLimits tight{.statements = 2};
    assert(parse("ab{{ messages }}", tight) == TemplateStatus::kOk);
    assert(parse("ab{{ messages }}cd", tight) == TemplateStatus::kTooManyStatements);

    // The default ceiling bounds a template that is large but not deep. Two
    // statements per run, so half the ceiling sits exactly on it.
    std::string many;
    for (int i = 0; i < 5000; ++i) {
        many += "x";
    }
    assert(parse(many) == TemplateStatus::kOk);

    std::string at_ceiling;
    std::string over_ceiling;
    for (std::uint32_t i = 0; i < kTemplateMaxStatements / 2u; ++i) {
        at_ceiling += "x{{ messages }}";
        over_ceiling += "x{{ messages }}";
    }
    over_ceiling += "y";
    assert(parse(at_ceiling) == TemplateStatus::kOk);
    assert(parse(over_ceiling) == TemplateStatus::kTooManyStatements);
}

void test_node_ceiling_fires() {
    // `[1, 2, 3]` is four nodes; a ceiling of three cannot hold it.
    const TemplateLimits tight{.nodes = 3};
    assert(parse("{{ [1, 2, 3] }}", tight) == TemplateStatus::kTooManyNodes);
    assert(parse("{{ [1, 2] }}", tight) == TemplateStatus::kOk);

    // A dict costs one node per key, one per value, and one for the mapping.
    assert(parse(R"({{ {"a": 1} }})", tight) == TemplateStatus::kOk);
    assert(parse(R"({{ {"a": 1, "b": 2} }})", tight) == TemplateStatus::kTooManyNodes);

    // And the default ceiling bounds a wide expression without a caller limit.
    std::string wide = "{{ [";
    for (int i = 0; i < 20000; ++i) {
        if (i != 0) {
            wide += ", ";
        }
        wide += "1";
    }
    wide += " ] }}";
    assert(parse(wide) == TemplateStatus::kTooManyNodes);
}

// --- the status surface -------------------------------------------------------

void test_status_surface_is_total() {
    assert(template_status_error_code(TemplateStatus::kOk) == nullptr);
    assert(std::string_view(template_status_name(TemplateStatus::kOk)) == "ok");

    // Every enumerator but kOk maps to a registered code, so no rejection can reach
    // an operator without one. kOk is the only success and has no code. `kTooManyNodes`
    // is the last enumerator, so the bound follows the enum instead of the 255 values
    // its underlying type could hold.
    for (int value = 1; value <= static_cast<int>(TemplateStatus::kTooManyNodes); ++value) {
        const auto status = static_cast<TemplateStatus>(value);
        assert(status != TemplateStatus::kOk);
        assert(template_status_error_code(status) != nullptr);
        assert(template_status_name(status) != nullptr);
    }

    // The three codes answer three different operator questions: is the model's
    // template outside the subset, is it too large, or is it broken.
    assert(std::string_view(template_status_error_code(TemplateStatus::kUnsupportedName)) ==
           "OKK-TPL-UNSUPPORTED");
    assert(std::string_view(template_status_error_code(TemplateStatus::kTooDeep)) ==
           "OKK-TPL-LIMIT");
    assert(std::string_view(template_status_error_code(TemplateStatus::kUnterminatedTag)) ==
           "OKK-TPL-MALFORMED");

    // A refused template leaves no AST behind, so a caller cannot render it by
    // accident after checking only the statement vector.
    TemplateAst ast;
    assert(parse_chat_template("{% macro x() %}{% endmacro %}", TemplateLimits{}, ast) !=
           TemplateStatus::kOk);
    assert(ast.statements.empty());
    assert(ast.expressions.empty());
    assert(ast.children.empty());
}

// A realistic template that uses most of the subset at once, because the
// individual constructs above can each parse while their combination cannot.
void test_realistic_template() {
    const std::string source = R"({%- if messages -%}
{%- for m in messages -%}
{{ m.role }}: {{ m.content | trim }}
{%- if not add_generation_prompt %}
{{ eos_token }}
{%- endif -%}
{%- endfor -%}
{%- endif -%}
{{ bos_token if add_generation_prompt else null }})";
    TemplateAst ast;
    assert(parse_chat_template(source, TemplateLimits{}, ast) == TemplateStatus::kOk);
    assert(!ast.statements.empty());
    assert(!ast.expressions.empty());
    assert(ast.expressions.size() <= okaki::loader::kTemplateMaxNodes);
    assert(ast.statements.size() <= okaki::loader::kTemplateMaxStatements);
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    test_expression_tag();
    test_comment_emits_nothing();
    test_block_bodies_are_flat_ranges();
    test_if_branches_in_source_order();
    test_name_and_literal_expressions();
    test_subscript_and_attribute_are_equivalent();
    test_container_literals();
    test_operators();
    test_string_escapes();
    test_every_supported_filter();
    test_whitespace_control_resolves_at_parse_time();

    test_unsupported_statements_are_refused();
    test_unsupported_expressions_are_refused();
    test_strip_marker_trims_only_its_own_run();
    test_conditional_without_else_is_refused();
    test_subscript_and_filter_arguments_descend_the_ceiling();
    test_nested_dict_literal_does_not_end_the_tag();
    test_block_closers_take_no_trailing_content();
    test_branches_after_else_are_refused();
    test_not_without_in_is_refused();
    test_postfix_whitespace_is_not_significant();
    test_dict_keys_must_be_literal_strings();
    test_for_targets_must_be_one_identifier();
    test_names_outside_the_context_are_refused();
    test_loop_variable_scope();
    test_unbalanced_and_unexpected_statements();
    test_unsupported_filters_are_refused();

    test_depth_ceiling_fires();
    test_statement_ceiling_fires();
    test_node_ceiling_fires();

    test_status_surface_is_total();
    test_realistic_template();

    return 0;
}