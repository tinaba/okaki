// Chat-template subset parsing (PR-026b, TF-02, design §7.3 module `loader`).
//
// A GGUF `chat_template` is model-supplied text that ends up inside every
// prompt, so it is untrusted input like the rest of the model file. It is
// parsed under the versioned subset in schema/templates/jinja-subset.yaml:
// nothing outside that subset is approximated, and every rejection is a status
// rather than an exception, an out-of-bounds read, or an unbounded allocation.
//
// Scope of this file: the compile half. `parse_chat_template` turns template
// source into a flat, non-recursive AST and refuses anything the subset does
// not list — a statement, an expression, a filter, or a context name — with a
// specific status. Rendering the AST is the second slice of PR-026b and is not
// part of this module.
//
// Two rules shape the whole design:
//
//   * The supported lists in the subset spec are closed. A name, a filter, or a
//     statement that is not in them is rejected here, never resolved to an empty
//     value at render time (TF-02, requirements §1 fail-closed policy). That is
//     what makes `{% macro %}`, `value.method()`, `loop.index` and an undeclared
//     context name impossible rather than merely unused.
//   * The AST is flat. Statements and expressions are arena-indexed vectors, so
//     nothing in a template is recursive: no recursive destructor, no recursive
//     evaluation, and a nesting ceiling that a caller can raise only by editing
//     this file and the spec together.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace okaki::loader {

// --- ceilings (schema/templates/jinja-subset.yaml `limits`) ------------------
//
// The values are the spec's provisional ones; the spec records that they are
// engineering starting points and that measured ceilings replace them before
// any certification claim. `max_output_bytes` is an output bound and belongs to
// the renderer, not here.
constexpr std::uint32_t kTemplateMaxDepth = 16;
constexpr std::uint32_t kTemplateMaxStatements = 4096;
constexpr std::uint32_t kTemplateMaxNodes = 16384;

// The ceilings a single parse may use. A caller passes its own copy so a test
// can prove a ceiling actually fires instead of trusting the constant.
struct TemplateLimits {
    std::uint32_t depth = kTemplateMaxDepth;
    std::uint32_t statements = kTemplateMaxStatements;
    std::uint32_t nodes = kTemplateMaxNodes;
};

enum class TemplateStatus : std::uint8_t {
    kOk = 0,
    // The template is well formed but asks for something the subset refuses.
    kUnsupportedStatement,   // {% macro %}, {% set %}, {% raw %}, ...
    kUnsupportedExpression,  // a method call, arithmetic, slicing, spread, walrus, trailing content
    kUnsupportedFilter,      // a filter outside the allowlist, or the wrong argument count
    kUnsupportedName,        // a name outside the declared context variables and loop bindings
    // The template is broken independently of the subset.
    kUnterminatedTag,        // a tag opened and was never closed
    kUnterminatedString,     // a string literal inside a tag was never closed
    kBadStringEscape,        // an escape outside \\ \' \" \n \r \t
    kEmptyExpression,        // {{ }} with nothing in it
    kBadNumberLiteral,       // a malformed or out-of-range number
    kBadDictKey,             // a dict key that is not a literal string
    kBadForTarget,           // {% for %} with anything but one plain identifier as its target
    kUnbalancedStatement,    // an if or for block that was never closed
    kUnexpectedStatement,    // {% elif %}/{% else %}/{% endif %}/{% endfor %} with nothing to close
    // The template is bounded out.
    kTooDeep,                // block or expression nesting beyond the ceiling
    kTooManyStatements,
    kTooManyNodes,
};

const char* template_status_name(TemplateStatus status) noexcept;

// The registered code (`schema/errors.yaml`) an operator is shown for a
// rejection, or `nullptr` for kOk. The registry is append-only, so this mapping
// only ever adds entries.
const char* template_status_error_code(TemplateStatus status) noexcept;

// --- AST ----------------------------------------------------------------------

// Sentinel for "this slot holds no expression".
constexpr std::uint32_t kNoTemplateExpr = 0xFFFFFFFFu;

// Every binary operator the subset supports. `kConcat` is `+` restricted to
// string and list operands; numeric arithmetic is not in the subset at all, so
// there is no subtraction, multiplication, division or remainder.
enum class TemplateBinOp : std::uint8_t {
    kEqual = 0,
    kNotEqual,
    kLess,
    kLessEqual,
    kGreater,
    kGreaterEqual,
    kIn,
    kNotIn,
    kAnd,
    kOr,
    kConcat,
};

enum class TemplateExprKind : std::uint8_t {
    kName = 0,       // resolves against a declared context variable or a loop binding
    kString,
    kInteger,
    kFloat,
    kBoolean,
    kNull,
    kList,
    kDict,
    kSubscript,      // value[key] and value.key, which the spec makes equivalent
    kComparison,     // == != < <= > >=
    kMembership,     // in / not in
    kBooleanOp,      // and / or
    kConcat,         // a + b
    kConditional,    // a if condition else b
    kNot,            // not a
    kFilter,         // a | name(arguments)
};

struct TemplateExpr {
    TemplateExprKind kind = TemplateExprKind::kNull;
    // Comparison, membership, boolean and concat all record which operator they
    // are; the other kinds leave this at its default and never read it.
    TemplateBinOp op = TemplateBinOp::kEqual;
    // kName: the identifier. kString: the literal's bytes exactly as they appear
    // between the quotes, escapes still escaped. kFilter: the filter name. The
    // other kinds leave this empty. All three borrow the template source, so the
    // AST owns nothing the caller's buffer does not already cover.
    std::string_view text;
    std::int64_t integer = 0;  // kInteger
    double real = 0.0;         // kFloat
    bool boolean = false;      // kBoolean

    // Children are positions in TemplateAst::children. They need not be
    // contiguous in TemplateAst::expressions, because the operands of a
    // conditional or a filter are built as whole subtrees before the parent
    // exists. The layout depends on the kind:
    //   kName, kString, kInteger, kFloat, kBoolean, kNull   none
    //   kList                                                the elements
    //   kDict                                               key, value, key, value, ...
    //   kNot                                                the operand
    //   kComparison, kMembership, kBooleanOp, kConcat       exactly two operands
    //   kSubscript                                          subject, key
    //   kConditional                                        value, condition, alternative
    //   kFilter                                             subject, then arguments in source order
    std::uint32_t children_begin = 0;
    std::uint32_t children_count = 0;
};

enum class TemplateStmtKind : std::uint8_t {
    kText = 0,    // literal bytes, emitted as they are
    kOutput,      // {{ expression }}
    kIf,          // {% if %} ... {% elif %} ... {% else %} ... {% endif %}
    kFor,         // {% for name in iterable %} ... {% endfor %}
};

// One `{% if %}` / `{% elif %}` / `{% else %}` branch. The trailing `else`
// branch carries kNoTemplateExpr as its condition.
struct TemplateBranch {
    std::uint32_t condition = kNoTemplateExpr;
    std::uint32_t body_begin = 0;
    std::uint32_t body_count = 0;
};

struct TemplateStatement {
    TemplateStmtKind kind = TemplateStmtKind::kText;
    // kText: the literal bytes, borrowed from the source.
    std::string_view text;
    // kOutput: the subject. kIf: this branch's condition, for the branch that
    // opened the block. kFor: the iterable. kNoTemplateExpr where unused.
    std::uint32_t expression = kNoTemplateExpr;
    // kFor: the single name the loop binds. Empty for every other kind.
    std::string_view loop_variable;
    // kFor: the loop body. An `{% if %}` leaves both unused: its bodies are the
    // `branches` below, starting with the branch that opened the block, so
    // nothing describes a branch twice.
    std::uint32_t body_begin = 0;
    std::uint32_t body_count = 0;
    // kIf only, holding the `{% elif %}` and `{% else %}` branches in source
    // order after the opening `{% if %}` branch.
    std::vector<TemplateBranch> branches;
};

struct TemplateAst {
    // Every statement at every nesting level, in source order. A block's body is
    // the contiguous range [body_begin, body_begin + body_count) of this vector,
    // because the parser appends depth-first and a body is exactly the span
    // written between its tags. Nested blocks therefore cost nothing extra and
    // nothing recursive is allocated or destroyed.
    std::vector<TemplateStatement> statements;
    // Every expression node, in the order the parser created them. A child is
    // always created before its parent, so a child index is always smaller than
    // the index of the node that holds it.
    std::vector<TemplateExpr> expressions;
    // Child indices, grouped per node and in source order. A node reads its
    // children as children[children_begin .. children_begin + children_count).
    // This arena is bounded by the node ceiling times the widest child count.
    std::vector<std::uint32_t> children;
};

// Parses `source` against the subset in schema/templates/jinja-subset.yaml.
//
// `out` is cleared first. On any status other than kOk it is cleared again, so a
// refused template can never be rendered by accident; the status is the only
// thing a caller acts on.
//
// Whitespace control is resolved here rather than deferred to the renderer:
// the hyphens are a property of the template's literal text, so the emitted text
// runs are trimmed while parsing and the AST carries no strip flags.
TemplateStatus parse_chat_template(std::string_view source, const TemplateLimits& limits,
                                   TemplateAst& out);

}  // namespace okaki::loader