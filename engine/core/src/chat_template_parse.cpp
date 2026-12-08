// Chat-template subset parsing. See okaki/chat_template.h for the contract and
// schema/templates/jinja-subset.yaml for the normative construct lists.
#include "okaki/chat_template.h"

#include <charconv>
#include <span>
#include <string>
#include <system_error>
#include <utility>

namespace okaki::loader {
namespace {

// --- the closed lists ---------------------------------------------------------
//
// These are transcriptions of schema/templates/jinja-subset.yaml, not opinions.
// Changing one without changing the spec (and its conformance vectors) makes the
// parser diverge from the registry it is supposed to enforce.

constexpr std::string_view kContextVariables[] = {
    "messages",
    "tools",
    "add_generation_prompt",
    "bos_token",
    "eos_token",
    "unk_token",
};

// The eleven supported filters and the argument count each signature takes.
// Only `join(separator)` and `replace(old, new)` take arguments.
struct FilterArity {
    std::string_view name;
    std::uint32_t arguments;
};

constexpr FilterArity kFilters[] = {
    {"trim", 0},
    {"length", 0},
    {"first", 0},
    {"last", 0},
    {"join", 1},
    {"lower", 0},
    {"upper", 0},
    {"replace", 2},
    {"int", 0},
    {"float", 0},
    {"tojson", 0},
};

// Every filter argument list is at most this long, so parsing one needs no
// heap allocation.
constexpr std::uint32_t kMaxFilterArguments = 2;

// The statements the subset supports. Everything else is refused by falling
// through to kUnsupportedStatement, which is what makes the unsupported list in
// the spec a closed set rather than a deny list.
bool is_context_variable(std::string_view name) noexcept {
    for (const std::string_view candidate : kContextVariables) {
        if (candidate == name) {
            return true;
        }
    }
    return false;
}

const FilterArity* find_filter(std::string_view name) noexcept {
    for (const FilterArity& filter : kFilters) {
        if (filter.name == name) {
            return &filter;
        }
    }
    return nullptr;
}

// --- characters ---------------------------------------------------------------

bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

bool is_ident_start(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool is_ident_char(char c) noexcept {
    return is_ident_start(c) || is_digit(c);
}

// The spec says "ASCII whitespace" for the `trim` filter and "every whitespace
// character" for whitespace control; both are read as this set, which is what a
// template author means and what a renderer can reproduce byte for byte.
bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

bool is_plain_identifier(std::string_view text) noexcept {
    if (text.empty() || !is_ident_start(text.front())) {
        return false;
    }
    for (const char c : text) {
        if (!is_ident_char(c)) {
            return false;
        }
    }
    return true;
}

std::string_view trim(std::string_view text) noexcept {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && is_ascii_space(text[begin])) {
        ++begin;
    }
    while (end > begin && is_ascii_space(text[end - 1])) {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string_view trim_start(std::string_view text) noexcept {
    std::size_t begin = 0;
    while (begin < text.size() && is_ascii_space(text[begin])) {
        ++begin;
    }
    return text.substr(begin);
}

std::string_view trim_end(std::string_view text) noexcept {
    std::size_t end = text.size();
    while (end > 0 && is_ascii_space(text[end - 1])) {
        --end;
    }
    return text.substr(0, end);
}

bool starts_with(std::string_view text, std::size_t at, std::string_view prefix) noexcept {
    return at <= text.size() && text.compare(at, prefix.size(), prefix) == 0;
}

// True when `text` ends with `keyword` as a whole word that follows something
// else. The "follows something else" part is what tells the `recursive` keyword of
// `{% for ... recursive %}` apart from an iterable that is itself spelled
// `recursive`, which name resolution refuses instead.
bool ends_with_keyword(std::string_view text, std::string_view keyword) noexcept {
    std::size_t end = text.size();
    while (end > 0 && is_ascii_space(text[end - 1])) {
        --end;
    }
    std::size_t begin = end;
    while (begin > 0 && is_ident_char(text[begin - 1])) {
        --begin;
    }
    return begin > 0 && end - begin == keyword.size() &&
           text.compare(begin, end - begin, keyword) == 0;
}

// Returns the offset just past the string literal starting at `start`, or npos
// when the literal is never closed. `start` must hold a quote.
std::size_t skip_string(std::string_view source, std::size_t start) noexcept {
    const char quote = source[start];
    std::size_t cursor = start + 1;
    while (cursor < source.size()) {
        const char c = source[cursor];
        if (c == '\\') {
            cursor += 2;
            continue;
        }
        if (c == quote) {
            return cursor + 1;
        }
        ++cursor;
    }
    return std::string_view::npos;
}

// --- tag scanning -------------------------------------------------------------

struct Tag {
    // Zero when the scan reached the end of the source without finding a tag.
    char opener = 0;
    std::string_view body;
    std::size_t begin = 0;  // offset of the opening brace
    std::size_t end = 0;    // offset just past the closing delimiter
    bool strip_before = false;
    bool strip_after = false;
};

// Finds the first tag at or after `from`. A lone `{` is literal text: the subset
// has no escape for it and no expression can start with a bare `{`.
//
// Returns kOk when a tag was found (Tag::opener set) and when the source simply
// ran out (Tag::opener left at zero); the two malformed results are reported as
// statuses.
TemplateStatus scan_tag(std::string_view source, std::size_t from, Tag& tag) noexcept {
    std::size_t pos = from;
    while (pos + 1 < source.size()) {
        const char next = source[pos + 1];
        if (source[pos] == '{' && (next == '{' || next == '%' || next == '#')) {
            break;
        }
        ++pos;
    }
    if (pos + 1 >= source.size()) {
        return TemplateStatus::kOk;  // no tag: the rest is literal text
    }

    const char opener = source[pos + 1];
    const char closer = (opener == '{') ? '}' : opener;
    std::size_t body_begin = pos + 2;
    if (body_begin < source.size() && source[body_begin] == '-') {
        ++body_begin;
    }

    // A comment body is raw text, so the spec's "nested comment markers are not
    // recognised" is implemented by not looking for strings inside it.
    //
    // A `}` only closes the tag when no dict literal is still open, so
    // `{{ {"a": {"b": 1}} | tojson }}` ends at the last `}}` and not at the first
    // one. Only `{` is tracked, because a dict literal is the sole place the
    // subset's grammar can put a `}` inside an expression, and the literals' own
    // strings are skipped above.
    std::size_t cursor = body_begin;
    std::size_t close_begin = source.size();
    std::size_t brace_depth = 0;
    bool found = false;
    while (cursor + 1 < source.size()) {
        const char c = source[cursor];
        if (opener != '#' && (c == '"' || c == '\'')) {
            const std::size_t after = skip_string(source, cursor);
            if (after == std::string_view::npos) {
                return TemplateStatus::kUnterminatedString;
            }
            cursor = after;
            continue;
        }
        if (c == '{') {
            ++brace_depth;
        } else if (c == '}' && brace_depth > 0) {
            --brace_depth;
        } else if (c == closer && source[cursor + 1] == '}') {
            close_begin = cursor;
            found = true;
            break;
        }
        ++cursor;
    }
    if (!found) {
        return TemplateStatus::kUnterminatedTag;
    }

    // A closing hyphen is a strip marker, not body text, so it is removed from
    // the body here rather than being re-parsed by every caller.
    const std::size_t tag_end = close_begin + 2;
    bool strip_after = false;
    if (close_begin > body_begin && source[close_begin - 1] == '-') {
        strip_after = true;
        --close_begin;
    }

    tag.opener = opener;
    tag.body = source.substr(body_begin, close_begin - body_begin);
    tag.begin = pos;
    tag.end = tag_end;
    tag.strip_before = source[pos + 2] == '-';
    tag.strip_after = strip_after;
    return TemplateStatus::kOk;
}

// --- expression parsing -------------------------------------------------------

// Parses one tag body into the shared expression arena. One instance per tag:
// the position cursor is per-tag state, and nothing recurses through the template
// itself. Every view a node keeps borrows the caller's template source, so the
// parser allocates nothing the AST has to own.
class ExprParser {
public:
    ExprParser(std::string_view body, const TemplateLimits& limits, TemplateAst& ast,
               std::span<const std::string_view> bindings) noexcept
        : body_(body), limits_(limits), ast_(ast), bindings_(bindings) {}

    // Parses the whole body and refuses anything left over, which is how the
    // spec's "no other content may appear inside the tag" is enforced. It is
    // also what turns every unsupported expression form into a rejection: an
    // operator the grammar has no rule for simply ends the parse early.
    std::uint32_t parse_complete() {
        const std::uint32_t node = parse_expression();
        if (status_ != TemplateStatus::kOk) {
            return kNoTemplateExpr;
        }
        skip_space();
        if (pos_ != body_.size()) {
            status_ = TemplateStatus::kUnsupportedExpression;
            return kNoTemplateExpr;
        }
        return node;
    }

    TemplateStatus status() const noexcept {
        return status_;
    }

private:
    char peek(std::size_t offset = 0) const noexcept {
        return pos_ + offset < body_.size() ? body_[pos_ + offset] : '\0';
    }

    void skip_space() noexcept {
        while (pos_ < body_.size() && is_ascii_space(body_[pos_])) {
            ++pos_;
        }
    }

    std::string_view read_word() {
        skip_space();
        const std::size_t begin = pos_;
        while (pos_ < body_.size() && is_ident_char(body_[pos_])) {
            ++pos_;
        }
        return body_.substr(begin, pos_ - begin);
    }

    // True when the cursor sits on `name=`, which is a keyword argument and has no
    // rule in this subset. `==` is a comparison operator, so the character after
    // the sign decides.
    bool starts_keyword_argument() const noexcept {
        std::size_t end = pos_;
        while (end < body_.size() && is_ident_char(body_[end])) {
            ++end;
        }
        if (end == pos_ || !is_ident_start(body_[pos_])) {
            return false;
        }
        return end < body_.size() && body_[end] == '=' &&
               (end + 1 >= body_.size() || body_[end + 1] != '=');
    }

    // Consumes `word` only when it is a whole word, so `nothing` never matches
    // the `not` in `not in`.
    bool match_word(std::string_view word) {
        skip_space();
        if (!starts_with(body_, pos_, word)) {
            return false;
        }
        const std::size_t after = pos_ + word.size();
        if (after < body_.size() && is_ident_char(body_[after])) {
            return false;
        }
        pos_ = after;
        return true;
    }

    bool enter_depth() {
        if (depth_ >= limits_.depth) {
            status_ = TemplateStatus::kTooDeep;
            return false;
        }
        ++depth_;
        return true;
    }

    void leave_depth() noexcept {
        --depth_;
    }

    std::uint32_t add_node(TemplateExpr node, std::span<const std::uint32_t> children) {
        if (ast_.expressions.size() >= limits_.nodes) {
            status_ = TemplateStatus::kTooManyNodes;
            return kNoTemplateExpr;
        }
        node.children_begin = static_cast<std::uint32_t>(ast_.children.size());
        node.children_count = static_cast<std::uint32_t>(children.size());
        const std::uint32_t index = static_cast<std::uint32_t>(ast_.expressions.size());
        ast_.expressions.push_back(node);
        for (const std::uint32_t child : children) {
            ast_.children.push_back(child);
        }
        return index;
    }

    std::uint32_t leaf(TemplateExpr node) {
        return add_node(node, std::span<const std::uint32_t>{});
    }

    std::uint32_t unary(std::uint32_t operand, TemplateExprKind kind) {
        const std::uint32_t children[1] = {operand};
        TemplateExpr node;
        node.kind = kind;
        return add_node(node, children);
    }

    std::uint32_t binary(std::uint32_t left, std::uint32_t right, TemplateBinOp op,
                         TemplateExprKind kind) {
        const std::uint32_t children[2] = {left, right};
        TemplateExpr node;
        node.kind = kind;
        node.op = op;
        return add_node(node, children);
    }

    // Precedence, lowest first: conditional, or, and, not, comparison, `+`,
    // filter, postfix, primary. Each level either consumes its operator or
    // returns without touching the cursor.
    std::uint32_t parse_expression() {
        const std::uint32_t value = parse_or();
        if (status_ != TemplateStatus::kOk || !match_word("if")) {
            return value;
        }
        if (!enter_depth()) {
            return kNoTemplateExpr;
        }
        const std::uint32_t condition = parse_or();
        if (status_ != TemplateStatus::kOk) {
            leave_depth();
            return kNoTemplateExpr;
        }
        if (!match_word("else")) {
            // The spec's `conditional` has three operands, so `a if b` is not an
            // expression at all. Leaving the status alone here would hand the
            // caller kOk together with the sentinel, i.e. a statement whose
            // expression slot indexes nothing.
            leave_depth();
            status_ = TemplateStatus::kUnsupportedExpression;
            return kNoTemplateExpr;
        }
        const std::uint32_t alternative = parse_expression();
        leave_depth();
        if (status_ != TemplateStatus::kOk) {
            return kNoTemplateExpr;
        }
        const std::uint32_t children[3] = {value, condition, alternative};
        TemplateExpr node;
        node.kind = TemplateExprKind::kConditional;
        return add_node(node, children);
    }

    std::uint32_t parse_or() {
        std::uint32_t left = parse_and();
        while (status_ == TemplateStatus::kOk && match_word("or")) {
            const std::uint32_t right = parse_and();
            if (status_ != TemplateStatus::kOk) {
                return kNoTemplateExpr;
            }
            left = binary(left, right, TemplateBinOp::kOr, TemplateExprKind::kBooleanOp);
        }
        return left;
    }

    std::uint32_t parse_and() {
        std::uint32_t left = parse_not();
        while (status_ == TemplateStatus::kOk && match_word("and")) {
            const std::uint32_t right = parse_not();
            if (status_ != TemplateStatus::kOk) {
                return kNoTemplateExpr;
            }
            left = binary(left, right, TemplateBinOp::kAnd, TemplateExprKind::kBooleanOp);
        }
        return left;
    }

    std::uint32_t parse_not() {
        if (!match_word("not")) {
            return parse_comparison();
        }
        if (!enter_depth()) {
            return kNoTemplateExpr;
        }
        const std::uint32_t operand = parse_not();
        leave_depth();
        if (status_ != TemplateStatus::kOk) {
            return kNoTemplateExpr;
        }
        return unary(operand, TemplateExprKind::kNot);
    }

    // At most one comparison operator per expression, which is what rejects the
    // spec's `chained_comparison`: after `a < b` the second `<` is left over and
    // parse_complete refuses it.
    std::uint32_t parse_comparison() {
        const std::uint32_t left = parse_concat();
        if (status_ != TemplateStatus::kOk) {
            return kNoTemplateExpr;
        }
        if (match_word("not")) {
            if (!match_word("in")) {
                // A `not` after an operand is only ever the start of `not in`;
                // the prefix operator is handled one level up. Consuming it here
                // and falling through would drop it and report kOk.
                status_ = TemplateStatus::kUnsupportedExpression;
                return kNoTemplateExpr;
            }
            const std::uint32_t right = parse_concat();
            if (status_ != TemplateStatus::kOk) {
                return kNoTemplateExpr;
            }
            return binary(left, right, TemplateBinOp::kNotIn, TemplateExprKind::kMembership);
        }
        if (match_word("in")) {
            const std::uint32_t right = parse_concat();
            if (status_ != TemplateStatus::kOk) {
                return kNoTemplateExpr;
            }
            return binary(left, right, TemplateBinOp::kIn, TemplateExprKind::kMembership);
        }

        TemplateBinOp op = TemplateBinOp::kEqual;
        if (!match_operator(op)) {
            return left;
        }
        const std::uint32_t right = parse_concat();
        if (status_ != TemplateStatus::kOk) {
            return kNoTemplateExpr;
        }
        return binary(left, right, op, TemplateExprKind::kComparison);
    }

    // Longest first, so `<` never swallows the start of `<=`.
    bool match_operator(TemplateBinOp& op) {
        struct Entry {
            std::string_view text;
            TemplateBinOp op;
        };
        static constexpr Entry entries[] = {
            {"==", TemplateBinOp::kEqual},
            {"!=", TemplateBinOp::kNotEqual},
            {"<=", TemplateBinOp::kLessEqual},
            {">=", TemplateBinOp::kGreaterEqual},
            {"<", TemplateBinOp::kLess},
            {">", TemplateBinOp::kGreater},
        };
        for (const Entry& entry : entries) {
            if (starts_with(body_, pos_, entry.text)) {
                pos_ += entry.text.size();
                op = entry.op;
                return true;
            }
        }
        return false;
    }

    std::uint32_t parse_concat() {
        std::uint32_t left = parse_filter();
        while (status_ == TemplateStatus::kOk) {
            skip_space();
            if (peek() != '+') {
                return left;
            }
            ++pos_;
            const std::uint32_t right = parse_filter();
            if (status_ != TemplateStatus::kOk) {
                return kNoTemplateExpr;
            }
            left = binary(left, right, TemplateBinOp::kConcat, TemplateExprKind::kConcat);
        }
        return left;
    }

    std::uint32_t parse_filter() {
        std::uint32_t value = parse_postfix();
        while (status_ == TemplateStatus::kOk) {
            skip_space();
            if (peek() != '|') {
                return value;
            }
            ++pos_;
            const std::string_view name = read_word();
            const FilterArity* arity = find_filter(name);
            if (arity == nullptr) {
                status_ = TemplateStatus::kUnsupportedFilter;
                return kNoTemplateExpr;
            }

            // Slots past `count` are never read: only `count + 1` children are
            // handed to add_node.
            std::uint32_t arguments[kMaxFilterArguments] = {};
            std::uint32_t count = 0;
            skip_space();
            if (peek() == '(') {
                ++pos_;
                while (true) {
                    skip_space();
                    if (pos_ >= body_.size()) {
                        status_ = TemplateStatus::kUnsupportedExpression;
                        return kNoTemplateExpr;
                    }
                    if (peek() == ')') {
                        break;
                    }
                    if (count > 0) {
                        if (peek() != ',') {
                            status_ = TemplateStatus::kUnsupportedExpression;
                            return kNoTemplateExpr;
                        }
                        ++pos_;
                        skip_space();
                        if (pos_ >= body_.size()) {
                            status_ = TemplateStatus::kUnsupportedExpression;
                            return kNoTemplateExpr;
                        }
                    }
                    if (peek() == ')') {
                        break;  // one trailing comma
                    }
                    // The array bound belongs in the guard, not only the registry
                    // arity behind the pointer: a registry entry that ever asks for
                    // more arguments than `arguments[]` has slots is refused here
                    // instead of storing past the end. Today every entry is <= 2,
                    // so this clause never decides on its own.
                    if (count >= arity->arguments || count >= kMaxFilterArguments) {
                        status_ = TemplateStatus::kUnsupportedFilter;
                        return kNoTemplateExpr;
                    }
                    // A keyword argument is refused before its value is parsed:
                    // `join(sep=", ")` has no rule in the subset grammar, and
                    // reporting that here beats reporting the unrelated name
                    // `sep` as unsupported.
                    if (starts_keyword_argument()) {
                        status_ = TemplateStatus::kUnsupportedFilter;
                        return kNoTemplateExpr;
                    }
                    // A filter argument is a whole expression, so it descends the
                    // same ceiling as every other descent: without it a chain of
                    // nested filter arguments recurses past limits_.depth.
                    if (!enter_depth()) {
                        return kNoTemplateExpr;
                    }
                    const std::uint32_t argument = parse_expression();
                    leave_depth();
                    if (status_ != TemplateStatus::kOk) {
                        return kNoTemplateExpr;
                    }
                    arguments[count++] = argument;
                }
                ++pos_;  // past ')'
            }
            if (count != arity->arguments) {
                status_ = TemplateStatus::kUnsupportedFilter;
                return kNoTemplateExpr;
            }

            const std::uint32_t children[3] = {value, arguments[0], arguments[1]};
            TemplateExpr node;
            node.kind = TemplateExprKind::kFilter;
            node.text = name;
            value = add_node(node, std::span<const std::uint32_t>(children, count + 1));
        }
        return value;
    }

    std::uint32_t parse_postfix() {
        std::uint32_t node = parse_primary();
        while (status_ == TemplateStatus::kOk) {
            // Whitespace is not significant between the tokens of an expression,
            // so `messages [0]` and `m . content` mean the same as `messages[0]`
            // and `m.content`, the way `+` and `|` already do.
            skip_space();
            if (peek() == '[') {
                ++pos_;
                // The key is a whole expression, so it descends the same ceiling
                // as the other descents; without it `a[a[a[...]]]` recurses past
                // limits_.depth and ends in a stack overflow instead of kTooDeep.
                if (!enter_depth()) {
                    return kNoTemplateExpr;
                }
                const std::uint32_t key = parse_expression();
                leave_depth();
                if (status_ != TemplateStatus::kOk) {
                    return kNoTemplateExpr;
                }
                skip_space();
                if (peek() != ']') {
                    // Anything but a single index is slicing, which the spec
                    // refuses; `value[1:2]` lands here.
                    status_ = TemplateStatus::kUnsupportedExpression;
                    return kNoTemplateExpr;
                }
                ++pos_;
                node = binary(node, key, TemplateBinOp::kEqual, TemplateExprKind::kSubscript);
                continue;
            }
            if (peek() == '.') {
                // Only a whole attribute name follows the dot. The cursor is left
                // before the dot when nothing does, so a dangling `a.` is reported
                // as trailing content instead of being dropped.
                std::size_t name_begin = pos_ + 1;
                while (name_begin < body_.size() && is_ascii_space(body_[name_begin])) {
                    ++name_begin;
                }
                if (name_begin >= body_.size() || !is_ident_start(body_[name_begin])) {
                    break;
                }
                pos_ = name_begin;
                const std::string_view name = read_word();
                skip_space();
                if (peek() == '(') {
                    status_ = TemplateStatus::kUnsupportedExpression;
                    return kNoTemplateExpr;
                }
                // `value.name` is the spec's `attribute`: a subscript with a
                // literal key, so the renderer has only one lookup path.
                TemplateExpr key;
                key.kind = TemplateExprKind::kString;
                key.text = name;
                const std::uint32_t key_index = leaf(key);
                if (status_ != TemplateStatus::kOk) {
                    return kNoTemplateExpr;
                }
                node = binary(node, key_index, TemplateBinOp::kEqual, TemplateExprKind::kSubscript);
                continue;
            }
            break;
        }
        return node;
    }

    std::uint32_t parse_primary() {
        skip_space();
        if (pos_ >= body_.size()) {
            status_ = TemplateStatus::kUnsupportedExpression;
            return kNoTemplateExpr;
        }
        const char c = peek();
        if (c == '(') {
            if (!enter_depth()) {
                return kNoTemplateExpr;
            }
            ++pos_;
            const std::uint32_t inner = parse_expression();
            leave_depth();
            if (status_ != TemplateStatus::kOk) {
                return kNoTemplateExpr;
            }
            skip_space();
            if (peek() != ')') {
                status_ = TemplateStatus::kUnsupportedExpression;
                return kNoTemplateExpr;
            }
            ++pos_;
            return inner;
        }
        if (c == '[') {
            return parse_list();
        }
        if (c == '{') {
            return parse_dict();
        }
        if (c == '"' || c == '\'') {
            return parse_string();
        }
        if (is_digit(c) || c == '-') {
            return parse_number();
        }
        if (is_ident_start(c)) {
            const std::string_view word = read_word();
            if (word == "true" || word == "false") {
                TemplateExpr node;
                node.kind = TemplateExprKind::kBoolean;
                node.boolean = (word == "true");
                return leaf(node);
            }
            if (word == "null") {
                TemplateExpr node;
                node.kind = TemplateExprKind::kNull;
                return leaf(node);
            }
            // One mechanism covers all three rejected name categories in the
            // spec: an undeclared name, an engine builtin such as `range`, and
            // `loop.index`, because none of them is a context variable or a loop
            // binding.
            if (!is_resolvable(word)) {
                status_ = TemplateStatus::kUnsupportedName;
                return kNoTemplateExpr;
            }
            TemplateExpr node;
            node.kind = TemplateExprKind::kName;
            node.text = word;
            return leaf(node);
        }
        status_ = TemplateStatus::kUnsupportedExpression;
        return kNoTemplateExpr;
    }

    bool is_resolvable(std::string_view name) const noexcept {
        if (is_context_variable(name)) {
            return true;
        }
        for (const std::string_view binding : bindings_) {
            if (binding == name) {
                return true;
            }
        }
        return false;
    }

    std::uint32_t parse_string() {
        const std::size_t begin = pos_;
        const std::size_t after = skip_string(body_, pos_);
        if (after == std::string_view::npos) {
            status_ = TemplateStatus::kUnterminatedString;
            return kNoTemplateExpr;
        }
        pos_ = after;
        TemplateExpr node;
        node.kind = TemplateExprKind::kString;
        node.text = body_.substr(begin + 1, after - begin - 2);
        if (!escapes_are_valid(node.text)) {
            status_ = TemplateStatus::kBadStringEscape;
            return kNoTemplateExpr;
        }
        return leaf(node);
    }

    // Refuses an escape this subset has no rule for. A `kString` node keeps its
    // source span and the renderer decodes it, so this only has to prove the span
    // is decodable: a bad escape is a fail-closed condition and must not be
    // discovered once the prompt is already being emitted.
    bool escapes_are_valid(std::string_view raw) const noexcept {
        std::size_t cursor = raw.find('\\');
        while (cursor != std::string_view::npos) {
            if (cursor + 1 >= raw.size()) {
                return false;
            }
            switch (raw[cursor + 1]) {
            case '\\':
            case '\'':
            case '"':
            case 'n':
            case 'r':
            case 't':
                break;
            // `\uXXXX` and the rest are refused rather than passed through:
            // a control character reaching a prompt unescaped is exactly the
            // kind of thing this parser exists to stop.
            default:
                return false;
            }
            cursor = raw.find('\\', cursor + 2);
        }
        return true;
    }

    std::uint32_t parse_number() {
        const std::size_t begin = pos_;
        if (peek() == '-') {
            ++pos_;
        }
        std::uint32_t digits = 0;
        while (is_digit(peek())) {
            ++pos_;
            ++digits;
        }
        if (digits == 0) {
            status_ = TemplateStatus::kBadNumberLiteral;
            return kNoTemplateExpr;
        }

        TemplateExpr node;
        const bool is_real = peek() == '.';
        if (is_real) {
            ++pos_;
            std::uint32_t fraction = 0;
            while (is_digit(peek())) {
                ++pos_;
                ++fraction;
            }
            if (fraction == 0) {
                status_ = TemplateStatus::kBadNumberLiteral;
                return kNoTemplateExpr;
            }
            node.kind = TemplateExprKind::kFloat;
        } else {
            node.kind = TemplateExprKind::kInteger;
        }

        const std::string_view token = body_.substr(begin, pos_ - begin);
        const char* first = token.data();
        const char* last = first + token.size();
        if (node.kind == TemplateExprKind::kInteger) {
            std::int64_t value = 0;
            const auto result = std::from_chars(first, last, value);
            if (result.ec != std::errc{} || result.ptr != last) {
                status_ = TemplateStatus::kBadNumberLiteral;
                return kNoTemplateExpr;
            }
            node.integer = value;
        } else {
            double value = 0.0;
            const auto result = std::from_chars(first, last, value);
            if (result.ec != std::errc{} || result.ptr != last) {
                status_ = TemplateStatus::kBadNumberLiteral;
                return kNoTemplateExpr;
            }
            node.real = value;
        }
        return leaf(node);
    }

    std::uint32_t parse_list() {
        if (!enter_depth()) {
            return kNoTemplateExpr;
        }
        ++pos_;  // past '['
        std::vector<std::uint32_t> items;
        while (true) {
            skip_space();
            if (pos_ >= body_.size()) {
                status_ = TemplateStatus::kUnsupportedExpression;
                return kNoTemplateExpr;
            }
            if (peek() == ']') {
                break;
            }
            const std::uint32_t item = parse_expression();
            if (status_ != TemplateStatus::kOk) {
                return kNoTemplateExpr;
            }
            items.push_back(item);
            skip_space();
            if (pos_ >= body_.size()) {
                status_ = TemplateStatus::kUnsupportedExpression;
                return kNoTemplateExpr;
            }
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == ']') {
                break;
            }
            status_ = TemplateStatus::kUnsupportedExpression;
            return kNoTemplateExpr;
        }
        ++pos_;  // past ']'
        leave_depth();
        if (status_ != TemplateStatus::kOk) {
            return kNoTemplateExpr;
        }
        TemplateExpr node;
        node.kind = TemplateExprKind::kList;
        return add_node(node, items);
    }

    std::uint32_t parse_dict() {
        if (!enter_depth()) {
            return kNoTemplateExpr;
        }
        ++pos_;  // past '{'
        std::vector<std::uint32_t> pairs;
        while (true) {
            skip_space();
            if (pos_ >= body_.size()) {
                status_ = TemplateStatus::kUnsupportedExpression;
                return kNoTemplateExpr;
            }
            if (peek() == '}') {
                break;
            }
            const char c = peek();
            if (c != '"' && c != '\'') {
                // A non-literal key would make the emitted key order and value
                // data-dependent; the spec requires literal string keys.
                status_ = TemplateStatus::kBadDictKey;
                return kNoTemplateExpr;
            }
            const std::uint32_t key = parse_string();
            if (status_ != TemplateStatus::kOk) {
                return kNoTemplateExpr;
            }
            skip_space();
            if (peek() != ':') {
                status_ = TemplateStatus::kBadDictKey;
                return kNoTemplateExpr;
            }
            ++pos_;
            const std::uint32_t value = parse_expression();
            if (status_ != TemplateStatus::kOk) {
                return kNoTemplateExpr;
            }
            pairs.push_back(key);
            pairs.push_back(value);
            skip_space();
            if (pos_ >= body_.size()) {
                status_ = TemplateStatus::kUnsupportedExpression;
                return kNoTemplateExpr;
            }
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == '}') {
                break;
            }
            status_ = TemplateStatus::kUnsupportedExpression;
            return kNoTemplateExpr;
        }
        ++pos_;  // past '}'
        leave_depth();
        if (status_ != TemplateStatus::kOk) {
            return kNoTemplateExpr;
        }
        TemplateExpr node;
        node.kind = TemplateExprKind::kDict;
        return add_node(node, pairs);
    }

    std::string_view body_;
    const TemplateLimits& limits_;
    TemplateAst& ast_;
    std::span<const std::string_view> bindings_;
    std::size_t pos_ = 0;
    std::uint32_t depth_ = 0;
    TemplateStatus status_ = TemplateStatus::kOk;
};

// --- statement parsing --------------------------------------------------------

// An open `{% if %}` or `{% for %}` block. `statement` is the index in
// TemplateAst::statements of the statement that opened it.
struct OpenBlock {
    TemplateStmtKind kind = TemplateStmtKind::kIf;
    std::size_t statement = 0;
};

class TemplateParser {
public:
    TemplateParser(std::string_view source, const TemplateLimits& limits, TemplateAst& out) noexcept
        : source_(source), limits_(limits), out_(out) {}

    TemplateStatus run() {
        std::size_t pos = 0;         // where the next tag scan starts
        std::size_t text_begin = 0;  // where the current literal run starts
        bool strip_next = false;
        while (status_ == TemplateStatus::kOk) {
            Tag tag;
            const TemplateStatus scanned = scan_tag(source_, pos, tag);
            if (scanned != TemplateStatus::kOk) {
                status_ = scanned;
                break;
            }
            if (tag.opener == 0) {
                // No tag follows, so only the previous tag's hyphen applies.
                emit_text(text_begin, source_.size(), strip_next, false);
                break;
            }

            // Both hyphens of this tag apply to the literal run that ends at it,
            // and they are applied before the run is pushed. Rewriting the last
            // pushed statement instead would corrupt the AST whenever that
            // statement belongs to an already-closed block body, which is what
            // `{% if x %} {% endif %}{{- bos }}` does.
            emit_text(text_begin, tag.begin, strip_next, tag.strip_before);
            pos = tag.end;
            text_begin = tag.end;
            if (tag.opener == '#') {
                // A comment emits nothing and binds nothing, so it leaves no
                // trace in the AST at all.
                strip_next = tag.strip_after;
                continue;
            }

            const TemplateStatus handled = handle_tag(tag);
            if (handled != TemplateStatus::kOk) {
                status_ = handled;
                break;
            }
            strip_next = tag.strip_after;
        }
        if (status_ == TemplateStatus::kOk && !blocks_.empty()) {
            status_ = TemplateStatus::kUnbalancedStatement;
        }
        return status_;
    }

private:
    // `strip_start` is the previous tag's closing hyphen and `strip_end` is this
    // tag's opening hyphen, so both ends of the run between them are trimmed here.
    // A run that trims away leaves no statement behind rather than an empty one.
    void emit_text(std::size_t begin, std::size_t end, bool strip_start, bool strip_end) {
        std::string_view text = source_.substr(begin, end - begin);
        if (strip_start) {
            text = trim_start(text);
        }
        if (strip_end) {
            text = trim_end(text);
        }
        if (text.empty()) {
            return;
        }
        TemplateStatement statement;
        statement.kind = TemplateStmtKind::kText;
        statement.text = text;
        if (push_statement(std::move(statement)) != TemplateStatus::kOk) {
            return;
        }
    }

    TemplateStatus push_statement(TemplateStatement statement) {
        if (out_.statements.size() >= limits_.statements) {
            status_ = TemplateStatus::kTooManyStatements;
            return status_;
        }
        out_.statements.push_back(std::move(statement));
        return TemplateStatus::kOk;
    }

    TemplateStatus handle_tag(const Tag& tag) {
        if (tag.opener == '{') {
            return handle_output(tag);
        }
        return handle_statement(tag);
    }

    TemplateStatus handle_output(const Tag& tag) {
        const std::string_view body = trim(tag.body);
        if (body.empty()) {
            status_ = TemplateStatus::kEmptyExpression;
            return status_;
        }
        ExprParser parser(body, limits_, out_, bindings_);
        const std::uint32_t node = parser.parse_complete();
        if (parser.status() != TemplateStatus::kOk) {
            status_ = parser.status();
            return status_;
        }
        TemplateStatement statement;
        statement.kind = TemplateStmtKind::kOutput;
        statement.expression = node;
        return push_statement(std::move(statement));
    }

    TemplateStatus handle_statement(const Tag& tag) {
        std::string_view body = trim(tag.body);
        const std::size_t keyword_end = word_end(body);
        const std::string_view keyword = body.substr(0, keyword_end);
        const std::string_view rest = trim(body.substr(keyword_end));

        if (keyword == "if") {
            return open_block(TemplateStmtKind::kIf, rest, std::string_view{});
        }
        if (keyword == "for") {
            return open_for(rest);
        }
        if (keyword == "elif") {
            return extend_if(rest, false);
        }
        if (keyword == "else") {
            // The subset's `{% else %}` takes no condition, so anything after it is
            // trailing content. Reading it would silently turn `{% else if cond %}`
            // into a branch that always runs.
            if (!rest.empty()) {
                status_ = TemplateStatus::kUnsupportedExpression;
                return status_;
            }
            return extend_if(rest, true);
        }
        if (keyword == "endif" || keyword == "endfor") {
            if (!rest.empty()) {
                status_ = TemplateStatus::kUnsupportedExpression;
                return status_;
            }
            return close_block(
                keyword == "endif" ? TemplateStmtKind::kIf : TemplateStmtKind::kFor);
        }
        // Everything the spec lists as unsupported -- macro, call, include,
        // import, extends, block, set, filter, with, raw, autoescape, namespace,
        // do, break, continue, and a recursive for -- lands here, along with any
        // statement this parser has never heard of.
        status_ = TemplateStatus::kUnsupportedStatement;
        return status_;
    }

    // Length of the leading word in an already-trimmed body.
    static std::size_t word_end(std::string_view body) noexcept {
        std::size_t end = 0;
        while (end < body.size() && is_ident_char(body[end])) {
            ++end;
        }
        return end;
    }

    TemplateStatus open_block(TemplateStmtKind kind, std::string_view body,
                              std::string_view loop_variable) {
        if (blocks_.size() >= limits_.depth) {
            status_ = TemplateStatus::kTooDeep;
            return status_;
        }
        std::uint32_t condition = kNoTemplateExpr;
        if (body.empty()) {
            // An `{% if %}` with no condition, or a `{% for %}` with no iterable.
            status_ = TemplateStatus::kEmptyExpression;
            return status_;
        }
        // The `{% if %}` condition and the `{% for %}` iterable are both parsed
        // here, before the statement is pushed and before a `for` binding exists,
        // so `{% for x in x %}` cannot see its own loop variable.
        ExprParser parser(body, limits_, out_, bindings_);
        condition = parser.parse_complete();
        if (parser.status() != TemplateStatus::kOk) {
            status_ = parser.status();
            return status_;
        }

        TemplateStatement statement;
        statement.kind = kind;
        statement.expression = condition;
        statement.loop_variable = loop_variable;
        const std::size_t index = out_.statements.size();
        const std::uint32_t body_begin = static_cast<std::uint32_t>(index + 1);
        if (kind == TemplateStmtKind::kIf) {
            // An `if` keeps its bodies only in `branches`, so there is exactly one
            // place that describes them; `body_begin`/`body_count` stay unused.
            statement.branches.push_back(TemplateBranch{condition, body_begin, 0});
        } else {
            statement.body_begin = body_begin;
        }
        if (push_statement(std::move(statement)) != TemplateStatus::kOk) {
            return status_;
        }

        blocks_.push_back(OpenBlock{kind, index});
        if (kind == TemplateStmtKind::kFor) {
            // The loop variable is bound after the iterable is parsed, so
            // `{% for x in x %}` cannot see its own binding, and it is bound for
            // the body only, because close_block pops it.
            bindings_.push_back(loop_variable);
        }
        return TemplateStatus::kOk;
    }

    TemplateStatus open_for(std::string_view body) {
        const std::size_t target_end = word_end(body);
        const std::string_view target = body.substr(0, target_end);
        if (!is_plain_identifier(target)) {
            // Tuple unpacking, a keyword, or nothing at all.
            status_ = TemplateStatus::kBadForTarget;
            return status_;
        }

        const std::string_view remainder = trim(body.substr(target_end));
        const std::size_t keyword_end = word_end(remainder);
        if (remainder.substr(0, keyword_end) != "in") {
            status_ = TemplateStatus::kBadForTarget;
            return status_;
        }
        const std::string_view iterable = trim(remainder.substr(keyword_end));
        if (ends_with_keyword(iterable, "recursive")) {
            // Recursion is out of the subset by construction, so it is named as a
            // statement rejection instead of surfacing as trailing expression text.
            status_ = TemplateStatus::kUnsupportedStatement;
            return status_;
        }
        return open_block(TemplateStmtKind::kFor, iterable, target);
    }

    TemplateStatus extend_if(std::string_view body, bool is_else) {
        if (blocks_.empty() || blocks_.back().kind != TemplateStmtKind::kIf) {
            status_ = TemplateStatus::kUnexpectedStatement;
            return status_;
        }
        std::uint32_t condition = kNoTemplateExpr;
        if (!is_else) {
            if (body.empty()) {
                status_ = TemplateStatus::kEmptyExpression;
                return status_;
            }
            ExprParser parser(body, limits_, out_, bindings_);
            condition = parser.parse_complete();
            if (parser.status() != TemplateStatus::kOk) {
                status_ = parser.status();
                return status_;
            }
        }
        // Re-fetch: parsing the condition appended to the expression arena, not
        // the statement arena, but the statement reference must not outlive a
        // reallocation anyway.
        const std::size_t index = blocks_.back().statement;
        TemplateStatement& statement = out_.statements[index];
        TemplateBranch& current = statement.branches.back();
        if (current.condition == kNoTemplateExpr) {
            // The last branch is the unconditional `{% else %}`, so an `{% elif %}`
            // or a second `{% else %}` after it could never be taken.
            status_ = TemplateStatus::kUnexpectedStatement;
            return status_;
        }
        const std::uint32_t body_begin = static_cast<std::uint32_t>(out_.statements.size());
        current.body_count = body_begin - current.body_begin;
        statement.branches.push_back(TemplateBranch{condition, body_begin, 0});
        return TemplateStatus::kOk;
    }

    TemplateStatus close_block(TemplateStmtKind kind) {
        if (blocks_.empty() || blocks_.back().kind != kind) {
            status_ = TemplateStatus::kUnexpectedStatement;
            return status_;
        }
        const std::size_t index = blocks_.back().statement;
        TemplateStatement& statement = out_.statements[index];
        const std::uint32_t body_begin = static_cast<std::uint32_t>(out_.statements.size());
        if (kind == TemplateStmtKind::kIf) {
            TemplateBranch& current = statement.branches.back();
            current.body_count = body_begin - current.body_begin;
        } else {
            statement.body_count = body_begin - statement.body_begin;
            bindings_.pop_back();
        }
        blocks_.pop_back();
        return TemplateStatus::kOk;
    }

    std::string_view source_;
    const TemplateLimits& limits_;
    TemplateAst& out_;
    std::vector<OpenBlock> blocks_;
    std::vector<std::string_view> bindings_;
    TemplateStatus status_ = TemplateStatus::kOk;
};

}  // namespace

const char* template_status_name(TemplateStatus status) noexcept {
    switch (status) {
    case TemplateStatus::kOk:
        return "ok";
    case TemplateStatus::kUnsupportedStatement:
        return "unsupported_statement";
    case TemplateStatus::kUnsupportedExpression:
        return "unsupported_expression";
    case TemplateStatus::kUnsupportedFilter:
        return "unsupported_filter";
    case TemplateStatus::kUnsupportedName:
        return "unsupported_name";
    case TemplateStatus::kUnterminatedTag:
        return "unterminated_tag";
    case TemplateStatus::kUnterminatedString:
        return "unterminated_string";
    case TemplateStatus::kBadStringEscape:
        return "bad_string_escape";
    case TemplateStatus::kEmptyExpression:
        return "empty_expression";
    case TemplateStatus::kBadNumberLiteral:
        return "bad_number_literal";
    case TemplateStatus::kBadDictKey:
        return "bad_dict_key";
    case TemplateStatus::kBadForTarget:
        return "bad_for_target";
    case TemplateStatus::kUnbalancedStatement:
        return "unbalanced_statement";
    case TemplateStatus::kUnexpectedStatement:
        return "unexpected_statement";
    case TemplateStatus::kTooDeep:
        return "too_deep";
    case TemplateStatus::kTooManyStatements:
        return "too_many_statements";
    case TemplateStatus::kTooManyNodes:
        return "too_many_nodes";
    }
    return "unknown";
}

const char* template_status_error_code(TemplateStatus status) noexcept {
    switch (status) {
    case TemplateStatus::kUnsupportedStatement:
    case TemplateStatus::kUnsupportedExpression:
    case TemplateStatus::kUnsupportedFilter:
    case TemplateStatus::kUnsupportedName:
    case TemplateStatus::kBadDictKey:
    case TemplateStatus::kBadForTarget:
    case TemplateStatus::kBadStringEscape:
        return "OKK-TPL-UNSUPPORTED";
    case TemplateStatus::kTooDeep:
    case TemplateStatus::kTooManyStatements:
    case TemplateStatus::kTooManyNodes:
        return "OKK-TPL-LIMIT";
    case TemplateStatus::kUnterminatedTag:
    case TemplateStatus::kUnterminatedString:
    case TemplateStatus::kEmptyExpression:
    case TemplateStatus::kBadNumberLiteral:
    case TemplateStatus::kUnbalancedStatement:
    case TemplateStatus::kUnexpectedStatement:
        return "OKK-TPL-MALFORMED";
    case TemplateStatus::kOk:
        break;
    }
    return nullptr;
}

TemplateStatus parse_chat_template(std::string_view source, const TemplateLimits& limits,
                                   TemplateAst& out) {
    out = TemplateAst{};
    TemplateParser parser(source, limits, out);
    const TemplateStatus status = parser.run();
    if (status == TemplateStatus::kOk) {
        return TemplateStatus::kOk;
    }
    // A refused template must not be renderable even by accident, so the partial
    // AST is discarded rather than left for a caller to inspect.
    out = TemplateAst{};
    return status;
}

}  // namespace okaki::loader