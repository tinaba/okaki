// Chat-template subset rendering. See okaki/chat_template_render.h for the
// contract and schema/templates/jinja-subset.yaml for the normative lists.
#include "okaki/chat_template_render.h"

#include <charconv>
#include <cmath>
#include <memory>
#include <system_error>
#include <utility>

namespace okaki::loader {
namespace {

// --- value classification ------------------------------------------------------

// The subset's operand classes. Comparisons compare like operands only and `+` is
// restricted to string and list operands, so the evaluator needs the class of a
// value before it needs the value.
enum class OperandKind : std::uint8_t {
    kString = 0,
    kInteger,
    kFloat,
    kBoolean,
    kList,
    kMapping,
    kNull,
};

OperandKind operand_kind(const TemplateValue& value) noexcept {
    switch (value.kind()) {
    case TemplateValue::Kind::kString:
        return OperandKind::kString;
    case TemplateValue::Kind::kInteger:
        return OperandKind::kInteger;
    case TemplateValue::Kind::kFloat:
        return OperandKind::kFloat;
    case TemplateValue::Kind::kBoolean:
        return OperandKind::kBoolean;
    case TemplateValue::Kind::kList:
        return OperandKind::kList;
    case TemplateValue::Kind::kMapping:
        return OperandKind::kMapping;
    case TemplateValue::Kind::kNull:
        return OperandKind::kNull;
    }
    return OperandKind::kNull;
}

// An integer and a float count as like operands: the subset's comparison rule is
// about not comparing unrelated domains (a string against a list), not about
// refusing the one widening its own numeric literals already allow. Every other
// pair must match exactly.
bool operands_compare_like(OperandKind left, OperandKind right) noexcept {
    if (left == right) {
        return true;
    }
    const bool numeric_left = left == OperandKind::kInteger || left == OperandKind::kFloat;
    const bool numeric_right = right == OperandKind::kInteger || right == OperandKind::kFloat;
    return numeric_left && numeric_right;
}

bool as_double(const TemplateValue& value, double& out) noexcept {
    if (value.kind() == TemplateValue::Kind::kInteger) {
        out = static_cast<double>(value.integer());
        return true;
    }
    if (value.kind() == TemplateValue::Kind::kFloat) {
        out = value.real();
        return true;
    }
    return false;
}

// --- loop scopes ---------------------------------------------------------------

// One live `{% for %}` binding. The renderer owns these rather than the context:
// a binding is render-time state that changes every pass, so putting it in the
// caller's `TemplateContext` would make rendering mutate its input and would
// leave that context unusable for the next render.
struct LoopScope {
    std::string name;
    TemplateValue value;
};

// --- work-stack frames --------------------------------------------------------

// Statement-level work. The evaluator carries these on an explicit stack rather
// than recursing over the statement tree, so template depth costs heap and not
// the caller's stack.
//
// A block does not replace the frame that found it. `{% if %}` and `{% for %}`
// push their body *on top of* the statement frame that contains them, so when
// the body runs out the outer frame resumes at the statement after the block.
// That is what keeps a template's tail from being dropped, which a scheme that
// swapped the block in for the statement would do silently.
struct Frame {
    enum class Kind : std::uint8_t {
        kStatements = 0,  // run statements [begin, end)
        kFor,             // run the passes of the `{% for %}` at `index`
    };
    Kind kind = Kind::kStatements;
    // kFor: the index of the `{% for %}` statement that opened the frame, whose
    // body range and loop variable the frame reads. kStatements: unused.
    std::uint32_t index = 0;
    // kStatements: the range left to run. `begin` doubles as the statement index
    // a block reads, because the cursor stands on the statement being handled.
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
    // kFor: the iteration target, the next element to bind, and the passes left.
    TemplateValue target;
    std::uint32_t cursor = 0;
    std::size_t remaining = 0;
    // kFor: the loop scope this frame owns, and whether the target has been
    // evaluated yet. `started` is what tells a frame that has not begun from one
    // that has simply run out of passes.
    std::size_t scope_index = 0;
    bool started = false;
};

// The result of one expression evaluation: a value, or the status that stopped
// it. The status carries the cause, so the operator can be told which of the
// context failures happened rather than only that one did.
struct Evaluated {
    enum class Tag : std::uint8_t {
        kValue = 0,
        kError,
    };
    Tag tag = Tag::kValue;
    TemplateValue value;
    RenderStatus status = RenderStatus::kOk;

    static Evaluated ok(TemplateValue produced) noexcept {
        Evaluated result;
        result.value = std::move(produced);
        return result;
    }

    static Evaluated fail(RenderStatus failed) noexcept {
        Evaluated result;
        result.tag = Tag::kError;
        result.status = failed;
        return result;
    }
};

// A frame-stack depth guard. The parser already bounds expression nesting by
// `TemplateLimits::depth`; this is the independent bound for a hand-built AST
// that never went through the parser, so evaluation cannot walk off the stack.
constexpr std::uint32_t kMaxFrameDepth = 256;

// The largest filter-argument vector this module accepts. The parser already
// refuses more than two (`kMaxFilterArguments` in the parse translation unit),
// so this is a second bound rather than the primary one. It carries its own name
// because unity batching (`OKAKI_UNITY_BUILD`, ON in the CI presets) merges the
// two sources into one translation unit: repeating the parser's identifier there
// is a conflicting redefinition — the parse copy is `std::uint32_t` — rather than
// two TU-local symbols, and the two bounds are meant to stay independently editable.
constexpr std::size_t kMaxFilterArgumentsAtEval = 2;

// --- string literals -----------------------------------------------------------

// Decodes a `kString` node's bytes. The parser proved at parse time that every
// escape is one of `\\ \' \" \n \r \t`, so the only failure left is a span that
// ends in a backslash; the status exists so a hand-built AST fails closed rather
// than emitting a stray backslash.
Evaluated decode_string_literal(std::string_view raw) {
    std::string decoded;
    decoded.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '\\') {
            decoded.push_back(raw[i]);
            continue;
        }
        if (i + 1 >= raw.size()) {
            return Evaluated::fail(RenderStatus::kBadStringEscape);
        }
        const char escaped = raw[++i];
        switch (escaped) {
        case '\\':
            decoded.push_back('\\');
            break;
        case '\'':
            decoded.push_back('\'');
            break;
        case '"':
            decoded.push_back('"');
            break;
        case 'n':
            decoded.push_back('\n');
            break;
        case 'r':
            decoded.push_back('\r');
            break;
        case 't':
            decoded.push_back('\t');
            break;
        default:
            // Unreachable for a parsed AST: the parser refuses every other
            // escape. Kept as a fail-closed default rather than a pass-through.
            return Evaluated::fail(RenderStatus::kBadStringEscape);
        }
    }
    return Evaluated::ok(TemplateValue::string(std::move(decoded)));
}

// --- scalar rendering ----------------------------------------------------------

// The shortest round-trip decimal form of a double, which `std::to_chars` gives
// directly and which `tojson` also needs. A non-finite value has no such form and
// the subset has no literal for it, so it is a type mismatch.
bool write_double(double number, std::string& out) {
    if (!std::isfinite(number)) {
        return false;
    }
    char buffer[64] = {};
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), number);
    if (result.ec != std::errc{} || result.ptr == buffer) {
        return false;
    }
    out.append(buffer, static_cast<std::size_t>(result.ptr - buffer));
    return true;
}

bool write_integer(std::int64_t number, std::string& out) {
    char buffer[24] = {};
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), number);
    if (result.ec != std::errc{}) {
        return false;
    }
    out.append(buffer, static_cast<std::size_t>(result.ptr - buffer));
    return true;
}

// The scalar rendering of a value, i.e. what `{{ value }}` emits. A list or a
// mapping has no scalar rendering, so it is a type mismatch rather than an empty
// emission: `tojson` is the subset's only path to a structure in the output.
Evaluated scalar_text(const TemplateValue& value) {
    std::string text;
    switch (value.kind()) {
    case TemplateValue::Kind::kNull:
        return Evaluated::ok(TemplateValue::string(std::string{}));
    case TemplateValue::Kind::kString:
        return Evaluated::ok(TemplateValue::string(value.text()));
    case TemplateValue::Kind::kBoolean:
        return Evaluated::ok(TemplateValue::string(value.boolean() ? "true" : "false"));
    case TemplateValue::Kind::kInteger:
        if (!write_integer(value.integer(), text)) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        return Evaluated::ok(TemplateValue::string(std::move(text)));
    case TemplateValue::Kind::kFloat:
        if (!write_double(value.real(), text)) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        return Evaluated::ok(TemplateValue::string(std::move(text)));
    case TemplateValue::Kind::kList:
    case TemplateValue::Kind::kMapping:
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    return Evaluated::fail(RenderStatus::kTypeMismatch);
}

// --- tojson --------------------------------------------------------------------

void write_unicode_escape(std::uint32_t unit, std::string& out) {
    static constexpr char kHex[] = "0123456789abcdef";
    out.append("\\u");
    for (int shift = 12; shift >= 0; shift -= 4) {
        out.push_back(kHex[(unit >> shift) & 0x0FU]);
    }
}

// Decodes the UTF-8 sequence starting at `text[begin]`. Returns false for a
// truncated sequence, a continuation byte where one cannot follow, an overlong
// encoding, an encoded surrogate, or a code point past U+10FFFF. Every one of
// those has no code point to escape, and guessing one would silently change the
// document, so the caller refuses instead.
bool decode_utf8(std::string_view text, std::size_t begin, std::uint32_t& code_point) noexcept {
    static constexpr std::uint8_t kPayloadMask[] = {0x7FU, 0x1FU, 0x0FU, 0x07U};
    const unsigned char lead = static_cast<unsigned char>(text[begin]);
    unsigned extra;
    std::uint32_t floor;
    if (lead < 0x80U) {
        extra = 0;
        floor = 0;
    } else if (lead >= 0xC2U && lead <= 0xDFU) {
        extra = 1;
        floor = 0x80U;
    } else if (lead >= 0xE0U && lead <= 0xEFU) {
        extra = 2;
        floor = 0x800U;
    } else if (lead >= 0xF0U && lead <= 0xF4U) {
        extra = 3;
        floor = 0x10000U;
    } else {
        // 0x80-0xC1 and 0xF5-0xFF never start a sequence.
        return false;
    }
    if (text.size() - begin < extra + 1) {
        return false;
    }
    code_point = lead & kPayloadMask[extra];
    for (std::size_t i = 1; i <= extra; ++i) {
        const unsigned char byte = static_cast<unsigned char>(text[begin + i]);
        if ((byte & 0xC0U) != 0x80U) {
            return false;
        }
        code_point = (code_point << 6) | (byte & 0x3FU);
    }
    if (code_point < floor || code_point > 0x10FFFFU ||
        (code_point >= 0xD800U && code_point <= 0xDFFFU)) {
        return false;
    }
    return true;
}

// Writes `text` as one JSON string. The spec escapes quote, backslash, control
// characters, and every non-ASCII code point as \uXXXX, with no insignificant
// whitespace and no escaping of the forward slash.
RenderStatus write_json_escaped(std::string_view text, std::string& out) {
    out.push_back('"');
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char byte = static_cast<unsigned char>(text[i]);
        if (byte < 0x80U) {
            switch (byte) {
            case '"':
                out.append("\\\"");
                ++i;
                continue;
            case '\\':
                out.append("\\\\");
                ++i;
                continue;
            case '\n':
                out.append("\\n");
                ++i;
                continue;
            case '\r':
                out.append("\\r");
                ++i;
                continue;
            case '\t':
                out.append("\\t");
                ++i;
                continue;
            default:
                break;
            }
            if (byte < 0x20U) {
                write_unicode_escape(byte, out);
            } else {
                out.push_back(static_cast<char>(byte));
            }
            ++i;
            continue;
        }
        std::uint32_t code_point = 0;
        if (!decode_utf8(text, i, code_point)) {
            return RenderStatus::kBadStringEscape;
        }
        if (code_point >= 0x10000U) {
            // Beyond the basic plane: one escape per UTF-16 unit, high then low.
            const std::uint32_t offset = code_point - 0x10000U;
            write_unicode_escape(0xD800U + (offset >> 10), out);
            write_unicode_escape(0xDC00U + (offset & 0x03FFU), out);
        } else {
            write_unicode_escape(code_point, out);
        }
        i += code_point < 0x800U ? 2 : (code_point < 0x10000U ? 3 : 4);
    }
    out.push_back('"');
    return RenderStatus::kOk;
}

// Serialises one value. Nesting is bounded by the same guard the evaluator uses,
// because a `tojson` subject is a value the template already built from list and
// dict literals the parser bounded.
Evaluated to_json(const TemplateValue& value, std::uint32_t depth = 0);

Evaluated to_json(const TemplateValue& value, std::uint32_t depth) {
    if (depth > kMaxFrameDepth) {
        return Evaluated::fail(RenderStatus::kOutputTooLarge);
    }
    std::string out;
    switch (value.kind()) {
    case TemplateValue::Kind::kNull:
        out = "null";
        break;
    case TemplateValue::Kind::kBoolean:
        out = value.boolean() ? "true" : "false";
        break;
    case TemplateValue::Kind::kInteger:
        if (!write_integer(value.integer(), out)) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        break;
    case TemplateValue::Kind::kFloat:
        if (!write_double(value.real(), out)) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        break;
    case TemplateValue::Kind::kString:
        if (write_json_escaped(value.text(), out) != RenderStatus::kOk) {
            return Evaluated::fail(RenderStatus::kBadStringEscape);
        }
        break;
    case TemplateValue::Kind::kList: {
        out.push_back('[');
        for (std::size_t i = 0; i < value.elements().size(); ++i) {
            if (i != 0) {
                out.push_back(',');
            }
            const Evaluated item = to_json(value.elements()[i], depth + 1);
            if (item.tag == Evaluated::Tag::kError) {
                return item;
            }
            out.append(item.value.text());
        }
        out.push_back(']');
        break;
    }
    case TemplateValue::Kind::kMapping: {
        out.push_back('{');
        for (std::size_t i = 0; i < value.entries().size(); ++i) {
            if (i != 0) {
                out.push_back(',');
            }
            const TemplateValue& key = value.entries()[i].first;
            if (key.kind() != TemplateValue::Kind::kString) {
                return Evaluated::fail(RenderStatus::kTypeMismatch);
            }
            if (write_json_escaped(key.text(), out) != RenderStatus::kOk) {
                return Evaluated::fail(RenderStatus::kBadStringEscape);
            }
            out.push_back(':');
            const Evaluated item = to_json(value.entries()[i].second, depth + 1);
            if (item.tag == Evaluated::Tag::kError) {
                return item;
            }
            out.append(item.value.text());
        }
        out.push_back('}');
        break;
    }
    }
    return Evaluated::ok(TemplateValue::string(std::move(out)));
}

// --- filters -------------------------------------------------------------------

// Trims ASCII whitespace from both ends. Spelled with `string_view`'s own
// searches rather than a predicate helper: `chat_template_parse.cpp` declares an
// identically-named one, and unity batching (`OKAKI_UNITY_BUILD`, ON in the CI
// presets) concatenates the two sources into a single translation unit, where a
// repeated anonymous-namespace name is a redefinition instead of two TU-local
// symbols. Both searchers see the same set, so the result is unchanged.
std::string_view trim_ascii(std::string_view text) noexcept {
    constexpr std::string_view kAsciiSpace = " \t\n\v\f\r";
    const std::size_t begin = text.find_first_not_of(kAsciiSpace);
    if (begin == std::string_view::npos) {
        return std::string_view{};
    }
    const std::size_t end = text.find_last_not_of(kAsciiSpace) + 1;
    return text.substr(begin, end - begin);
}

// A decimal parse that accepts an optional leading sign and nothing else, so
// `"12 "` and `"1e3"` are refused rather than truncated to a prefix.
bool parse_integer_strict(std::string_view text, std::int64_t& out) noexcept {
    if (text.empty()) {
        return false;
    }
    const char* first = text.data();
    const char* last = first + text.size();
    auto result = std::from_chars(first, last, out);
    if (result.ec != std::errc{} || result.ptr != last) {
        return false;
    }
    return true;
}

bool parse_double_strict(std::string_view text, double& out) noexcept {
    if (text.empty()) {
        return false;
    }
    const char* first = text.data();
    const char* last = first + text.size();
    auto result = std::from_chars(first, last, out);
    if (result.ec != std::errc{} || result.ptr != last) {
        return false;
    }
    return true;
}

// Replaces every non-overlapping occurrence of `old` with `new`, which is what
// the spec's `replace` says. An empty `old` is refused rather than inserted
// between every character, because the subset gives no rule for it.
Evaluated replace_all(std::string_view subject, std::string_view old_text,
                      std::string_view new_text) {
    if (old_text.empty()) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    std::string out;
    out.reserve(subject.size());
    std::size_t cursor = 0;
    while (cursor <= subject.size()) {
        const std::size_t hit = subject.find(old_text, cursor);
        if (hit == std::string_view::npos) {
            out.append(subject.substr(cursor));
            break;
        }
        out.append(subject.substr(cursor, hit - cursor));
        out.append(new_text);
        cursor = hit + old_text.size();
    }
    return Evaluated::ok(TemplateValue::string(std::move(out)));
}

// Applies one allowlisted filter. The parser validates the name and the argument
// count; this checks the operand kinds, which the spec lists as rejections.
Evaluated apply_filter(std::string_view name, const TemplateValue& subject,
                       const std::vector<TemplateValue>& arguments) {
    if (arguments.size() > kMaxFilterArgumentsAtEval) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    const OperandKind kind = operand_kind(subject);
    if (name == "trim") {
        if (kind != OperandKind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        return Evaluated::ok(TemplateValue::string(std::string(trim_ascii(subject.text()))));
    }
    if (name == "length") {
        if (kind == OperandKind::kString) {
            return Evaluated::ok(TemplateValue::integer(static_cast<std::int64_t>(subject.text().size())));
        }
        if (kind == OperandKind::kList) {
            return Evaluated::ok(TemplateValue::integer(static_cast<std::int64_t>(subject.elements().size())));
        }
        // Mappings and scalars are refused by the spec's `length` rejection.
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    if (name == "first" || name == "last") {
        if (kind == OperandKind::kList) {
            if (subject.elements().empty()) {
                return Evaluated::fail(RenderStatus::kTypeMismatch);
            }
            return Evaluated::ok(name == "first" ? subject.elements().front() : subject.elements().back());
        }
        if (kind == OperandKind::kString) {
            if (subject.text().empty()) {
                return Evaluated::fail(RenderStatus::kTypeMismatch);
            }
            const std::size_t index = name == "first" ? 0 : subject.text().size() - 1;
            return Evaluated::ok(TemplateValue::string(std::string(1, subject.text()[index])));
        }
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    if (name == "join") {
        if (kind != OperandKind::kList) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        if (arguments.size() != 1 || operand_kind(arguments[0]) != OperandKind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        const std::string& separator = arguments[0].text();
        std::string out;
        for (std::size_t i = 0; i < subject.elements().size(); ++i) {
            if (operand_kind(subject.elements()[i]) != OperandKind::kString) {
                return Evaluated::fail(RenderStatus::kTypeMismatch);
            }
            if (i != 0) {
                out.append(separator);
            }
            out.append(subject.elements()[i].text());
        }
        return Evaluated::ok(TemplateValue::string(std::move(out)));
    }
    if (name == "lower" || name == "upper") {
        if (kind != OperandKind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        std::string out = subject.text();
        for (char& c : out) {
            if (name == "lower" && c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c - 'A' + 'a');
            } else if (name == "upper" && c >= 'a' && c <= 'z') {
                c = static_cast<char>(c - 'a' + 'A');
            }
        }
        return Evaluated::ok(TemplateValue::string(std::move(out)));
    }
    if (name == "replace") {
        if (kind != OperandKind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        if (arguments.size() != 2 || operand_kind(arguments[0]) != OperandKind::kString ||
            operand_kind(arguments[1]) != OperandKind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        return replace_all(subject.text(), arguments[0].text(), arguments[1].text());
    }
    if (name == "int") {
        if (kind == OperandKind::kInteger) {
            return Evaluated::ok(subject);
        }
        if (kind != OperandKind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        std::int64_t number = 0;
        if (!parse_integer_strict(subject.text(), number)) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        return Evaluated::ok(TemplateValue::integer(number));
    }
    if (name == "float") {
        if (kind == OperandKind::kFloat) {
            return Evaluated::ok(subject);
        }
        if (kind != OperandKind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        double number = 0.0;
        if (!parse_double_strict(subject.text(), number)) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        return Evaluated::ok(TemplateValue::real(number));
    }
    if (name == "tojson") {
        return to_json(subject);
    }
    // Unreachable: the parser refuses every filter outside the allowlist.
    return Evaluated::fail(RenderStatus::kTypeMismatch);
}

// --- value relations -----------------------------------------------------------

// Equality, which the subset defines for every value kind. An integer and a
// float are different kinds but still comparable, so the numeric case is settled
// before the kind check; everything else must match kind exactly.
bool values_equal(const TemplateValue& left, const TemplateValue& right) {
    double a = 0.0;
    double b = 0.0;
    if (as_double(left, a) && as_double(right, b)) {
        return a == b;
    }
    if (left.kind() != right.kind()) {
        return false;
    }
    switch (left.kind()) {
    case TemplateValue::Kind::kNull:
        return true;
    case TemplateValue::Kind::kString:
        return left.text() == right.text();
    case TemplateValue::Kind::kInteger:
        return left.integer() == right.integer();
    case TemplateValue::Kind::kFloat:
        return left.real() == right.real();
    case TemplateValue::Kind::kBoolean:
        return left.boolean() == right.boolean();
    case TemplateValue::Kind::kList: {
        const std::vector<TemplateValue>& a_elements = left.elements();
        const std::vector<TemplateValue>& b_elements = right.elements();
        if (a_elements.size() != b_elements.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a_elements.size(); ++i) {
            if (!values_equal(a_elements[i], b_elements[i])) {
                return false;
            }
        }
        return true;
    }
    case TemplateValue::Kind::kMapping: {
        // Insertion order is part of a mapping's identity here, so two mappings
        // are equal only when they hold the same pairs in the same order. That
        // keeps `tojson` reproducible and gives equality a meaning that does not
        // depend on a hash seed.
        const auto& a_entries = left.entries();
        const auto& b_entries = right.entries();
        if (a_entries.size() != b_entries.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a_entries.size(); ++i) {
            if (!values_equal(a_entries[i].first, b_entries[i].first) ||
                !values_equal(a_entries[i].second, b_entries[i].second)) {
                return false;
            }
        }
        return true;
    }
    }
    return false;
}

// The ordering the subset allows: strings compare by bytes, numbers numerically.
// Returns false when the operands have no ordering at all, which is how a
// `<` over a list or a boolean is refused rather than answered with a guess.
bool ordering_sign(const TemplateValue& left, const TemplateValue& right, int& out) {
    if (operand_kind(left) == OperandKind::kString) {
        const int raw = left.text().compare(right.text());
        out = raw < 0 ? -1 : (raw > 0 ? 1 : 0);
        return true;
    }
    double a = 0.0;
    double b = 0.0;
    if (!as_double(left, a) || !as_double(right, b)) {
        return false;
    }
    // A NaN orders against nothing, including itself. Reporting a comparison
    // result for one would be inventing an answer the subset does not give.
    if (std::isnan(a) || std::isnan(b)) {
        return false;
    }
    out = a < b ? -1 : (a > b ? 1 : 0);
    return true;
}

// --- the renderer --------------------------------------------------------------

// The independent bound on expression recursion. The parser already refuses
// nesting past `TemplateLimits::depth`; this is the second bound for an AST that
// never went through the parser, so a caller cannot walk evaluation off the
// stack by building a deep chain by hand.
constexpr std::uint32_t kMaxExpressionDepth = 64;

class Renderer {
public:
    Renderer(const TemplateAst& ast, const TemplateContext& context, const RenderLimits& limits,
             std::string& out)
        : ast_(ast), context_(context), limits_(limits), out_(out) {}

    RenderStatus run() {
        if (ast_.statements.empty()) {
            return RenderStatus::kOk;
        }
        if (!push_frame(statements_frame(0, static_cast<std::uint32_t>(ast_.statements.size())))) {
            return RenderStatus::kTooDeep;
        }
        while (!stack_.empty()) {
            const RenderStatus status = step();
            if (status != RenderStatus::kOk) {
                return status;
            }
        }
        return RenderStatus::kOk;
    }

private:
    // Runs one unit of work. Nothing here blocks, so a template cannot stall a
    // render; every call pops, pushes, or leaves the top frame standing.
    RenderStatus step();

    // One pass of a `{% for %}` frame: set the target up on the first visit, bind
    // the next element and push the body otherwise, and end the loop when the
    // passes are used up.
    RenderStatus step_for(Frame& frame);

    // Chooses the branch of an `{% if %}` whose condition holds, in source order.
    // An empty range means no branch matched and there was no `{% else %}`, which
    // emits nothing rather than failing: that is what the chain means.
    RenderStatus select_branch(const TemplateStatement& opening, std::uint32_t& body_begin,
                               std::uint32_t& body_count);

    bool push_frame(Frame frame) {
        if (stack_.size() >= kMaxFrameDepth) {
            return false;
        }
        stack_.push_back(std::move(frame));
        return true;
    }

    // Pushes a frame on top of the one the cursor stands on and leaves that
    // frame's cursor where the caller put it. The caller must be finished with any
    // reference into `stack_`, because pushing may move every frame.
    RenderStatus push_on_top(Frame body) {
        if (!push_frame(std::move(body))) {
            return RenderStatus::kTooDeep;
        }
        return RenderStatus::kOk;
    }

    // The statement index just past the whole block, which is where the frame
    // containing the block resumes. The parser lays a block's body out contiguously
    // after the opening statement and closes the final piece at the end tag, so the
    // last branch of an `{% if %}` and the body of a `{% for %}` both end where the
    // block does. Reading it off the final branch rather than the chosen one is what
    // makes an `{% elif %}` chain resume correctly: the branches before the chosen
    // one are still inside the block.
    static std::uint32_t block_end(const TemplateStatement& statement) noexcept {
        if (!statement.branches.empty()) {
            const TemplateBranch& last = statement.branches.back();
            return last.body_begin + last.body_count;
        }
        return statement.body_begin + statement.body_count;
    }

    static Frame statements_frame(std::uint32_t begin, std::uint32_t count) noexcept {
        Frame frame;
        frame.begin = begin;
        frame.end = begin + count;
        return frame;
    }

    // The byte ceiling is measured against the total length of `out`, because the
    // bound that matters is the size of the document that reaches the model, not
    // the size of this call's contribution.
    RenderStatus append_text(std::string_view text) {
        if (text.empty()) {
            return RenderStatus::kOk;
        }
        if (static_cast<std::uint64_t>(out_.size()) + text.size() > limits_.max_output_bytes) {
            return RenderStatus::kOutputTooLarge;
        }
        out_.append(text);
        return RenderStatus::kOk;
    }

    // One expression node. `depth` bounds recursion for an AST the parser never
    // saw, and every recursive call passes `depth + 1`.
    Evaluated evaluate(std::uint32_t expression, std::uint32_t depth);

    Evaluated evaluate_list(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_dict(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_subscript(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_comparison(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_membership(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_boolean_op(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_concat(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_conditional(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_filter(const TemplateExpr& node, std::uint32_t depth);

    // A name resolves innermost-first. A loop variable never shadows a declared
    // context variable, because the renderer refuses to create one that would.
    Evaluated lookup_name(std::string_view name);

    // Children are addressed by expression index, matching `evaluate`.
    std::uint32_t child_of(const TemplateExpr& node, std::uint32_t index) const noexcept {
        return ast_.children[node.children_begin + index];
    }

    // Truthiness where the spec requires a boolean: an `if` condition, an
    // `and`/`or` operand, a `not` operand, and a conditional's condition. A
    // non-boolean there is a type mismatch rather than a silent false.
    static bool require_boolean(const TemplateValue& value, bool& out) noexcept {
        if (value.kind() != TemplateValue::Kind::kBoolean) {
            return false;
        }
        out = value.boolean();
        return true;
    }

    const TemplateAst& ast_;
    const TemplateContext& context_;
    const RenderLimits& limits_;
    std::string& out_;
    std::vector<Frame> stack_;
    std::vector<LoopScope> scopes_;
};

RenderStatus Renderer::step() {
    Frame& frame = stack_.back();
    if (frame.kind == Frame::Kind::kFor) {
        return step_for(frame);
    }
    if (frame.begin >= frame.end) {
        stack_.pop_back();
        return RenderStatus::kOk;
    }
    const TemplateStatement& statement = ast_.statements[frame.begin];
    switch (statement.kind) {
    case TemplateStmtKind::kText: {
        const RenderStatus status = append_text(statement.text);
        ++frame.begin;
        return status;
    }
    case TemplateStmtKind::kOutput: {
        const Evaluated produced = evaluate(statement.expression, 0);
        if (produced.tag == Evaluated::Tag::kError) {
            return produced.status;
        }
        const Evaluated text = scalar_text(produced.value);
        if (text.tag == Evaluated::Tag::kError) {
            return text.status;
        }
        const RenderStatus status = append_text(text.value.text());
        ++frame.begin;
        return status;
    }
    case TemplateStmtKind::kIf: {
        std::uint32_t chosen_begin = 0;
        std::uint32_t chosen_count = 0;
        const RenderStatus selected = select_branch(statement, chosen_begin, chosen_count);
        if (selected != RenderStatus::kOk) {
            return selected;
        }
        // The cursor jumps to the end of the whole block before the chosen branch
        // goes on top, so the frame below resumes with the statement after
        // `{% endif %}`. Pushing the branch *instead of* the enclosing frame would
        // drop the template's tail.
        frame.begin = block_end(statement);
        return push_on_top(statements_frame(chosen_begin, chosen_count));
    }
    case TemplateStmtKind::kFor: {
        Frame loop;
        loop.kind = Frame::Kind::kFor;
        loop.index = frame.begin;
        frame.begin = block_end(statement);
        return push_on_top(std::move(loop));
    }
    }
    return RenderStatus::kTypeMismatch;
}

RenderStatus Renderer::step_for(Frame& frame) {
    const TemplateStatement& opening = ast_.statements[frame.index];
    if (!frame.started) {
        // The parser admits a loop variable that shadows a context variable,
        // because a context variable is a resolvable name. The renderer is the half
        // of the pair that catches it, and rebinding the name silently is the one
        // thing that is not an option.
        if (context_.lookup(opening.loop_variable) != nullptr) {
            return RenderStatus::kShadowedName;
        }
        const Evaluated produced = evaluate(opening.expression, 0);
        if (produced.tag == Evaluated::Tag::kError) {
            return produced.status;
        }
        const TemplateValue& target = produced.value;
        const bool is_list = target.kind() == TemplateValue::Kind::kList;
        const bool is_string = target.kind() == TemplateValue::Kind::kString;
        if (!is_list && !is_string) {
            return RenderStatus::kNotIterable;
        }
        // Counted before the move: `target` borrows the evaluated value.
        const std::size_t passes = is_list ? target.elements().size()
                                           : static_cast<std::size_t>(target.text().size());
        frame.target = std::move(produced.value);
        frame.remaining = passes;
        frame.scope_index = scopes_.size();
        LoopScope scope;
        scope.name = std::string(opening.loop_variable);
        scopes_.push_back(std::move(scope));
        // Set last, so a refusal above leaves the frame unstarted and the next
        // visit retries the same setup rather than binding a scope that was never
        // pushed.
        frame.started = true;
        return RenderStatus::kOk;
    }
    if (frame.remaining == 0) {
        // Truncating rather than erasing at `scope_index`: loops are strictly
        // nested, so every scope above this one belongs to an inner loop that has
        // already finished, and this cannot leave one of them bound.
        scopes_.resize(frame.scope_index);
        stack_.pop_back();
        return RenderStatus::kOk;
    }
    --frame.remaining;
    const TemplateValue& target = frame.target;
    if (target.kind() == TemplateValue::Kind::kList) {
        scopes_[frame.scope_index].value = target.elements()[frame.cursor];
    } else {
        scopes_[frame.scope_index].value = TemplateValue::string(std::string(1, target.text()[frame.cursor]));
    }
    ++frame.cursor;
    // The body goes on top of the loop frame rather than in its place, so the loop
    // frame is still there for the next pass and the frame below still holds the
    // statements after `{% endfor %}`.
    return push_on_top(statements_frame(opening.body_begin, opening.body_count));
}

RenderStatus Renderer::select_branch(const TemplateStatement& opening, std::uint32_t& body_begin,
                                     std::uint32_t& body_count) {
    // The opening `{% if %}` branch is `branches[0]`: the parser records the chain
    // there from the first branch on, so one branch is described in exactly one
    // place and `{% elif %}` and `{% else %}` simply continue it.
    for (const TemplateBranch& branch : opening.branches) {
        if (branch.condition == kNoTemplateExpr) {
            // `{% else %}`: whatever is left of the chain, unconditionally.
            body_begin = branch.body_begin;
            body_count = branch.body_count;
            return RenderStatus::kOk;
        }
        const Evaluated condition = evaluate(branch.condition, 0);
        if (condition.tag == Evaluated::Tag::kError) {
            return condition.status;
        }
        bool flag = false;
        if (!require_boolean(condition.value, flag)) {
            return RenderStatus::kTypeMismatch;
        }
        if (flag) {
            body_begin = branch.body_begin;
            body_count = branch.body_count;
            return RenderStatus::kOk;
        }
    }
    body_begin = 0;
    body_count = 0;
    return RenderStatus::kOk;
}

Evaluated Renderer::lookup_name(std::string_view name) {
    for (std::size_t i = scopes_.size(); i-- > 0;) {
        if (scopes_[i].name == name) {
            return Evaluated::ok(scopes_[i].value);
        }
    }
    const TemplateValue* found = context_.lookup(name);
    if (found == nullptr) {
        return Evaluated::fail(RenderStatus::kUnknownName);
    }
    return Evaluated::ok(*found);
}

Evaluated Renderer::evaluate(std::uint32_t expression, std::uint32_t depth) {
    if (depth > kMaxExpressionDepth) {
        return Evaluated::fail(RenderStatus::kTooDeep);
    }
    const TemplateExpr& node = ast_.expressions[expression];
    switch (node.kind) {
    case TemplateExprKind::kName:
        return lookup_name(node.text);
    case TemplateExprKind::kString:
        return decode_string_literal(node.text);
    case TemplateExprKind::kInteger:
        return Evaluated::ok(TemplateValue::integer(node.integer));
    case TemplateExprKind::kFloat:
        return Evaluated::ok(TemplateValue::real(node.real));
    case TemplateExprKind::kBoolean:
        return Evaluated::ok(TemplateValue::boolean(node.boolean));
    case TemplateExprKind::kNull:
        return Evaluated::ok(TemplateValue::null());
    case TemplateExprKind::kList:
        return evaluate_list(node, depth);
    case TemplateExprKind::kDict:
        return evaluate_dict(node, depth);
    case TemplateExprKind::kSubscript:
        return evaluate_subscript(node, depth);
    case TemplateExprKind::kComparison:
        return evaluate_comparison(node, depth);
    case TemplateExprKind::kMembership:
        return evaluate_membership(node, depth);
    case TemplateExprKind::kBooleanOp:
        return evaluate_boolean_op(node, depth);
    case TemplateExprKind::kConcat:
        return evaluate_concat(node, depth);
    case TemplateExprKind::kConditional:
        return evaluate_conditional(node, depth);
    case TemplateExprKind::kNot: {
        const Evaluated operand = evaluate(child_of(node, 0), depth + 1);
        if (operand.tag == Evaluated::Tag::kError) {
            return operand;
        }
        bool flag = false;
        if (!require_boolean(operand.value, flag)) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        return Evaluated::ok(TemplateValue::boolean(!flag));
    }
    case TemplateExprKind::kFilter:
        return evaluate_filter(node, depth);
    }
    return Evaluated::fail(RenderStatus::kTypeMismatch);
}

Evaluated Renderer::evaluate_list(const TemplateExpr& node, std::uint32_t depth) {
    std::vector<TemplateValue> elements;
    elements.reserve(node.children_count);
    for (std::uint32_t i = 0; i < node.children_count; ++i) {
        const Evaluated item = evaluate(child_of(node, i), depth + 1);
        if (item.tag == Evaluated::Tag::kError) {
            return item;
        }
        elements.push_back(std::move(item.value));
    }
    return Evaluated::ok(TemplateValue::list(std::move(elements)));
}

Evaluated Renderer::evaluate_dict(const TemplateExpr& node, std::uint32_t depth) {
    std::vector<std::pair<TemplateValue, TemplateValue>> entries;
    entries.reserve(node.children_count / 2);
    for (std::uint32_t i = 0; i + 1 < node.children_count; i += 2) {
        const Evaluated key = evaluate(child_of(node, i), depth + 1);
        if (key.tag == Evaluated::Tag::kError) {
            return key;
        }
        // The parser refuses a key that is not a literal string, so this is the
        // second bound: a hand-built AST cannot smuggle in a key that nothing
        // could ever look up.
        if (key.value.kind() != TemplateValue::Kind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        const Evaluated value = evaluate(child_of(node, i + 1), depth + 1);
        if (value.tag == Evaluated::Tag::kError) {
            return value;
        }
        entries.emplace_back(std::move(key.value), std::move(value.value));
    }
    return Evaluated::ok(TemplateValue::mapping(std::move(entries)));
}

Evaluated Renderer::evaluate_subscript(const TemplateExpr& node, std::uint32_t depth) {
    const Evaluated subject = evaluate(child_of(node, 0), depth + 1);
    if (subject.tag == Evaluated::Tag::kError) {
        return subject;
    }
    const Evaluated key = evaluate(child_of(node, 1), depth + 1);
    if (key.tag == Evaluated::Tag::kError) {
        return key;
    }
    if (subject.value.kind() == TemplateValue::Kind::kList) {
        if (key.value.kind() != TemplateValue::Kind::kInteger) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        const std::int64_t index = key.value.integer();
        if (index < 0 || static_cast<std::size_t>(index) >= subject.value.elements().size()) {
            return Evaluated::fail(RenderStatus::kMissingKey);
        }
        return Evaluated::ok(subject.value.elements()[static_cast<std::size_t>(index)]);
    }
    if (subject.value.kind() == TemplateValue::Kind::kMapping) {
        if (key.value.kind() != TemplateValue::Kind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        const TemplateValue* found = TemplateContext::find_key(subject.value, key.value);
        if (found == nullptr) {
            // The subset requires a missing key to fail rather than substitute an
            // empty string, which is the whole point of a closed context.
            return Evaluated::fail(RenderStatus::kMissingKey);
        }
        return Evaluated::ok(*found);
    }
    return Evaluated::fail(RenderStatus::kTypeMismatch);
}

Evaluated Renderer::evaluate_comparison(const TemplateExpr& node, std::uint32_t depth) {
    const Evaluated left = evaluate(child_of(node, 0), depth + 1);
    if (left.tag == Evaluated::Tag::kError) {
        return left;
    }
    const Evaluated right = evaluate(child_of(node, 1), depth + 1);
    if (right.tag == Evaluated::Tag::kError) {
        return right;
    }
    if (!operands_compare_like(operand_kind(left.value), operand_kind(right.value))) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    const bool equality = node.op == TemplateBinOp::kEqual || node.op == TemplateBinOp::kNotEqual;
    int sign = 0;
    if (!equality && !ordering_sign(left.value, right.value, sign)) {
        // Ordering a list, a mapping, a boolean or null is not in the subset.
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    switch (node.op) {
    case TemplateBinOp::kEqual:
        return Evaluated::ok(TemplateValue::boolean(values_equal(left.value, right.value)));
    case TemplateBinOp::kNotEqual:
        return Evaluated::ok(TemplateValue::boolean(!values_equal(left.value, right.value)));
    case TemplateBinOp::kLess:
        return Evaluated::ok(TemplateValue::boolean(sign < 0));
    case TemplateBinOp::kLessEqual:
        return Evaluated::ok(TemplateValue::boolean(sign <= 0));
    case TemplateBinOp::kGreater:
        return Evaluated::ok(TemplateValue::boolean(sign > 0));
    case TemplateBinOp::kGreaterEqual:
        return Evaluated::ok(TemplateValue::boolean(sign >= 0));
    default:
        // `in`, `not in`, `and`, `or` and `+` are other expression kinds.
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
}

Evaluated Renderer::evaluate_membership(const TemplateExpr& node, std::uint32_t depth) {
    const Evaluated needle = evaluate(child_of(node, 0), depth + 1);
    if (needle.tag == Evaluated::Tag::kError) {
        return needle;
    }
    const Evaluated haystack = evaluate(child_of(node, 1), depth + 1);
    if (haystack.tag == Evaluated::Tag::kError) {
        return haystack;
    }
    bool contains = false;
    if (haystack.value.kind() == TemplateValue::Kind::kList) {
        for (const TemplateValue& element : haystack.value.elements()) {
            if (values_equal(element, needle.value)) {
                contains = true;
                break;
            }
        }
    } else if (haystack.value.kind() == TemplateValue::Kind::kString) {
        if (needle.value.kind() != TemplateValue::Kind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        contains = haystack.value.text().find(needle.value.text()) != std::string::npos;
    } else {
        // Membership in a mapping, a number or null is not in the subset.
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    return Evaluated::ok(TemplateValue::boolean(node.op == TemplateBinOp::kNotIn ? !contains : contains));
}

Evaluated Renderer::evaluate_boolean_op(const TemplateExpr& node, std::uint32_t depth) {
    if (node.op != TemplateBinOp::kAnd && node.op != TemplateBinOp::kOr) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    const Evaluated left = evaluate(child_of(node, 0), depth + 1);
    if (left.tag == Evaluated::Tag::kError) {
        return left;
    }
    bool flag = false;
    if (!require_boolean(left.value, flag)) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    // Short-circuit, as the subset specifies. The unselected operand is not
    // evaluated at all, so a failure inside it cannot fail the render.
    if ((node.op == TemplateBinOp::kOr && flag) || (node.op == TemplateBinOp::kAnd && !flag)) {
        return Evaluated::ok(TemplateValue::boolean(flag));
    }
    const Evaluated right = evaluate(child_of(node, 1), depth + 1);
    if (right.tag == Evaluated::Tag::kError) {
        return right;
    }
    bool other = false;
    if (!require_boolean(right.value, other)) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    return Evaluated::ok(TemplateValue::boolean(node.op == TemplateBinOp::kOr ? (flag || other)
                                                                             : (flag && other)));
}

Evaluated Renderer::evaluate_concat(const TemplateExpr& node, std::uint32_t depth) {
    const Evaluated left = evaluate(child_of(node, 0), depth + 1);
    if (left.tag == Evaluated::Tag::kError) {
        return left;
    }
    const Evaluated right = evaluate(child_of(node, 1), depth + 1);
    if (right.tag == Evaluated::Tag::kError) {
        return right;
    }
    if (left.value.kind() == TemplateValue::Kind::kString &&
        right.value.kind() == TemplateValue::Kind::kString) {
        return Evaluated::ok(TemplateValue::string(left.value.text() + right.value.text()));
    }
    if (left.value.kind() == TemplateValue::Kind::kList &&
        right.value.kind() == TemplateValue::Kind::kList) {
        std::vector<TemplateValue> elements = left.value.elements();
        elements.insert(elements.end(), right.value.elements().begin(), right.value.elements().end());
        return Evaluated::ok(TemplateValue::list(std::move(elements)));
    }
    // Numeric arithmetic is outside the subset, so `+` here is concatenation or
    // nothing; a number on either side is a mismatch rather than a sum.
    return Evaluated::fail(RenderStatus::kTypeMismatch);
}

Evaluated Renderer::evaluate_conditional(const TemplateExpr& node, std::uint32_t depth) {
    // The condition first, and then exactly one operand: the unselected one is
    // never evaluated, so a failing branch cannot fail the render.
    const Evaluated condition = evaluate(child_of(node, 1), depth + 1);
    if (condition.tag == Evaluated::Tag::kError) {
        return condition;
    }
    bool flag = false;
    if (!require_boolean(condition.value, flag)) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    return evaluate(child_of(node, flag ? 0 : 2), depth + 1);
}

Evaluated Renderer::evaluate_filter(const TemplateExpr& node, std::uint32_t depth) {
    if (node.children_count == 0) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    const Evaluated subject = evaluate(child_of(node, 0), depth + 1);
    if (subject.tag == Evaluated::Tag::kError) {
        return subject;
    }
    std::vector<TemplateValue> arguments;
    arguments.reserve(node.children_count - 1);
    for (std::uint32_t i = 1; i < node.children_count; ++i) {
        const Evaluated argument = evaluate(child_of(node, i), depth + 1);
        if (argument.tag == Evaluated::Tag::kError) {
            return argument;
        }
        arguments.push_back(std::move(argument.value));
    }
    return apply_filter(node.text, subject.value, arguments);
}

}  // namespace

// --- status reporting ----------------------------------------------------------

const char* render_status_name(RenderStatus status) noexcept {
    switch (status) {
    case RenderStatus::kOk:
        return "ok";
    case RenderStatus::kUnknownName:
        return "unknown_name";
    case RenderStatus::kMissingKey:
        return "missing_key";
    case RenderStatus::kNotIterable:
        return "not_iterable";
    case RenderStatus::kShadowedName:
        return "shadowed_name";
    case RenderStatus::kTypeMismatch:
        return "type_mismatch";
    case RenderStatus::kOutputTooLarge:
        return "output_too_large";
    case RenderStatus::kTooDeep:
        return "too_deep";
    case RenderStatus::kBadStringEscape:
        return "bad_string_escape";
    }
    return "unknown";
}

const char* render_status_error_code(RenderStatus status) noexcept {
    switch (status) {
    case RenderStatus::kUnknownName:
    case RenderStatus::kMissingKey:
    case RenderStatus::kNotIterable:
    case RenderStatus::kShadowedName:
    case RenderStatus::kBadStringEscape:
        return "OKK-TPL-UNSUPPORTED";
    case RenderStatus::kOutputTooLarge:
    case RenderStatus::kTooDeep:
        return "OKK-TPL-LIMIT";
    case RenderStatus::kTypeMismatch:
        return "OKK-TPL-MALFORMED";
    case RenderStatus::kOk:
        break;
    }
    return nullptr;
}

// --- value and context ---------------------------------------------------------

TemplateValue TemplateValue::mapping(std::vector<std::pair<TemplateValue, TemplateValue>> entries)
    noexcept {
    TemplateValue value;
    value.kind_ = Kind::kMapping;
    value.entries_ = std::move(entries);
    return value;
}

bool TemplateContext::declare(std::string_view name, TemplateValue value) {
    for (const Declared& existing : declared_) {
        if (existing.name == name) {
            return false;
        }
    }
    declared_.push_back(Declared{name, std::move(value)});
    return true;
}

const TemplateValue* TemplateContext::lookup(std::string_view name) const noexcept {
    for (const Declared& entry : declared_) {
        if (entry.name == name) {
            return &entry.value;
        }
    }
    return nullptr;
}

const TemplateValue* TemplateContext::find_key(const TemplateValue& subject,
                                               const TemplateValue& key) noexcept {
    if (subject.kind() != TemplateValue::Kind::kMapping || key.kind() != TemplateValue::Kind::kString) {
        return nullptr;
    }
    for (const auto& entry : subject.entries()) {
        if (entry.first.kind() == TemplateValue::Kind::kString && entry.first.text() == key.text()) {
            return &entry.second;
        }
    }
    return nullptr;
}

// --- entry point ---------------------------------------------------------------

RenderStatus render_chat_template(const TemplateAst& ast, const TemplateContext& context,
                                  const RenderLimits& limits, std::string& out) {
    // Rendering appends to `out` so a caller that builds one document from
    // several renders keeps them in order, and the ceiling sees the whole
    // document. A failure restores the length the caller handed in, because a
    // partially rendered prompt is not a prompt and the caller should not have
    // to truncate to a length it never tracked.
    const std::size_t prefix = out.size();
    Renderer renderer(ast, context, limits, out);
    const RenderStatus status = renderer.run();
    if (status != RenderStatus::kOk) {
        out.resize(prefix);
        return status;
    }
    return RenderStatus::kOk;
}

}  // namespace okaki::loader
