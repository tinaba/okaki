// Chat-template subset rendering. See okaki/chat_template_render.h for the
// contract and schema/templates/jinja-subset.yaml for the normative lists.
#include "okaki/chat_template_render.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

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

// Like operands: the subset's comparison rule (`supported.expressions.comparison`,
// "compares like operands only; mixed operand types are a render error") is stated
// over the operand kinds the same list defines, and integer and float are two of
// them. So an integer compared with a float is refused rather than widened: a
// widening would compare the pair through a `double`, and two distinct large
// integers collapse onto one `double`, which is an answer the subset never gave.
// Numeric equality and ordering are decided separately, over exact operands, where
// a float on one side still compares against an integer on the other.
bool operands_compare_like(OperandKind left, OperandKind right) noexcept {
    return left == right;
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
    // kFor over a string: the byte offset the next pass binds, or 0 for a list.
    // Held on the frame because the frame is what survives between passes, so each
    // pass advances from where the last one stopped instead of walking the sequence
    // again — and, for a long string, walking it again per pass would make the loop
    // quadratic. An offset rather than a width, because code points in one string
    // are not all the same width.
    std::size_t pass_offset = 0;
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

// --- string sequences ----------------------------------------------------------

// Whether `size` bytes cannot be built inside `ceiling`. The ceiling is an upper
// bound rather than a one-past-the-end, so exactly `ceiling` bytes fit; this is the
// same reading `append_text` gives the document ceiling. The default ceiling is the
// largest `std::size_t`, so a caller that passes no bound keeps building as it
// always did.
bool out_would_exceed(std::size_t ceiling, std::size_t size) noexcept {
    return size > ceiling;
}

// The subset treats a string as a sequence of characters for `length`, `first`,
// `last` and `{% for %}` binding. Counting bytes would answer those with a
// different number for every non-ASCII text, and slicing bytes would emit a
// fragment that is not valid UTF-8 — the same text `tojson` reads as code points.
// So the sequence operations decode, and a byte string that does not decode has no
// code points to count: it is a type mismatch rather than a guess.
//
// `decode_utf8` already holds the whole rejection rule — truncated sequence,
// continuation byte out of place, overlong encoding, encoded surrogate, code
// point past U+10FFFF — so these count and slice with it instead of restating it.

// The byte length of the code point starting at `text[begin]`, or 0 when it does
// not start one. `decode_utf8`, defined below, holds the rejection rule.
std::size_t utf8_sequence_length(std::string_view text, std::size_t begin) noexcept;

// Decodes `text` into code-point spans. Returns false when any sequence fails to
// decode, and true otherwise — including for the empty string, whose zero spans
// are a real count and not a failure, so `length` answers 0 and a `{% for %}`
// runs zero passes instead of refusing. `out` receives one entry per code point:
// its byte span within `text`, so a slice stays a view onto the original and
// copying the text is never needed to answer `first`.
bool utf8_code_point_spans(std::string_view text, std::vector<std::pair<std::size_t, std::size_t>>& out) {
    out.clear();
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t length = utf8_sequence_length(text, i);
        if (length == 0) {
            out.clear();
            return false;
        }
        out.emplace_back(i, length);
        i += length;
    }
    return true;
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

std::size_t utf8_sequence_length(std::string_view text, std::size_t begin) noexcept {
    std::uint32_t code_point = 0;
    if (!decode_utf8(text, begin, code_point)) {
        return 0;
    }
    return code_point < 0x80U ? 1 : (code_point < 0x800U ? 2 : (code_point < 0x10000U ? 3 : 4));
}

// Writes `text` as one JSON string. The spec escapes quote, backslash, control
// characters, and every non-ASCII code point as \uXXXX, with no insignificant
// whitespace and no escaping of the forward slash.
//
// `ceiling` bounds `out` as it grows. Escaping multiplies length — up to six bytes
// per non-ASCII character, twelve per supplementary one — so a string that fits
// the ceiling can serialise to several times its own size, and stopping only when
// the result is appended would build the whole thing first. A refusal here is
// `kOutputTooLarge`, not `kBadStringEscape`: the text was well formed, the bound
// was not reachable.
RenderStatus write_json_escaped(std::string_view text, std::string& out,
                                std::size_t ceiling = static_cast<std::size_t>(-1)) {
    out.push_back('"');
    for (std::size_t i = 0; i < text.size();) {
        if (out_would_exceed(ceiling, out.size())) {
            return RenderStatus::kOutputTooLarge;
        }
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
//
// `ceiling` bounds the serialisation as it is built. Escaping is where a value
// grows: one non-ASCII character becomes six bytes and a surrogate pair becomes
// twelve, so a subject that fits the ceiling can serialise to several times that.
// Bounding only what gets appended would let the whole document be built first.
Evaluated to_json(const TemplateValue& value, std::uint32_t depth = 0,
                  std::size_t ceiling = static_cast<std::size_t>(-1));

Evaluated to_json(const TemplateValue& value, std::uint32_t depth, std::size_t ceiling) {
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
    case TemplateValue::Kind::kString: {
        // The two refusals are different failures: a malformed sequence is a bad
        // value, a ceiling is a bound the caller set. Collapsing them here would
        // report an oversized document as a corrupt one.
        const RenderStatus written = write_json_escaped(value.text(), out, ceiling);
        if (written != RenderStatus::kOk) {
            return Evaluated::fail(written);
        }
        break;
    }
    case TemplateValue::Kind::kList: {
        out.push_back('[');
        for (std::size_t i = 0; i < value.elements().size(); ++i) {
            if (i != 0) {
                out.push_back(',');
            }
            Evaluated item = to_json(value.elements()[i], depth + 1, ceiling);
            if (item.tag == Evaluated::Tag::kError) {
                return item;
            }
            if (out_would_exceed(ceiling, out.size() + item.value.text().size())) {
                return Evaluated::fail(RenderStatus::kOutputTooLarge);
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
            const RenderStatus written = write_json_escaped(key.text(), out, ceiling);
            if (written != RenderStatus::kOk) {
                return Evaluated::fail(written);
            }
            out.push_back(':');
            Evaluated item = to_json(value.entries()[i].second, depth + 1, ceiling);
            if (item.tag == Evaluated::Tag::kError) {
                return item;
            }
            if (out_would_exceed(ceiling, out.size() + item.value.text().size())) {
                return Evaluated::fail(RenderStatus::kOutputTooLarge);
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

// The spelling both decimal filters accept: an optional `-`, then digits, then at
// most one `.`, with nothing before, between or after them. The subset's `int` and
// `float` say "decimal ... parse of a string" and refuse a malformed decimal
// string, so the accepted spelling is the subset's own and not `from_chars`'.
//
// A `-` is admitted because the literal grammar spells one: `parse_number` reads a
// leading hyphen as part of a number, so `{{ -1 }}` is a template the subset
// accepts and a `int` operand may carry the sign. A `+` is not, because no literal
// in `supported.expressions.syntax` spells it. So the sign is admitted only where
// the subset itself writes it, and everything else `std::from_chars` would also
// accept — an exponent, a thousands separator, a sign inside the digits — is
// refused.
//
// The spelling is validated here rather than left to `from_chars`, because
// `from_chars` is not the subset's grammar: its floating-point overload also
// accepts the non-finite spellings `inf`, `nan` and their case variants, which
// would let a condition compare against a value the subset cannot write.
//
// Returns false when the text is not that spelling at all. `body` is the span
// without the sign, which is what a caller then checks the point and digit rules
// over.
bool scan_decimal_spelling(std::string_view text, std::string_view& body) {
    std::size_t i = 0;
    if (i < text.size() && text[i] == '-') {
        ++i;
    }
    body = text.substr(i);
    while (i < text.size() && ((text[i] >= '0' && text[i] <= '9') || text[i] == '.')) {
        ++i;
    }
    // A bare sign or a bare point is not a decimal.
    if (body.empty()) {
        return false;
    }
    // Trailing content of any kind: `"12 "`, `"1e3"`, `"1.5.5"`.
    return i == text.size();
}

// A decimal integer parse that admits a leading `-` and nothing else, so `""`,
// `"-"`, `"12 "`, `"1e3"` and `"+12"` are refused rather than read as zero,
// truncated to a prefix, or read past the sign.
//
// The conversion is `std::from_chars` over the whole signed string — the same call
// the literal parser makes — so the two agree on every value, including
// `-9223372036854775808`, whose magnitude is one past the positive bound and which
// a parse that accumulated the magnitude first would overflow before negating.
// The integer overload reads no leading `+`, no whitespace and no base prefix, so
// the subset's spelling needs no second validation; partial consumption and a
// value outside `std::int64_t` are both refused rather than answered from a
// prefix or a saturation that would compare equal to a real value.
bool parse_integer_strict(std::string_view text, std::int64_t& out) noexcept {
    std::int64_t value = 0;
    // Both arguments come from one named buffer: `bugprone-suspicious-
    // stringview-data-usage` cannot prove that a second `.data()` call names
    // the same buffer as the end pointer.
    const char* first = text.data();
    const char* last = first + text.size();
    const auto result = std::from_chars(first, last, value);
    if (result.ec != std::errc{} || result.ptr != last) {
        return false;
    }
    out = value;
    return true;
}

// A decimal float parse. A `.` is admitted where the spelling carries one, so
// `"1.5"` and `".5"` parse and `"1.5f"`, `"1_000"`, `"1e3"` and `"+1.5"` do not.
// The parsed value must be finite: the subset has no literal for infinity or NaN,
// so a value that is not finite has neither a rendering nor an ordering.
//
// The spelling is validated first, and the conversion then takes the whole string
// in one `std::from_chars` call — the same call the literal parser makes — so
// `("1.0000000000000003" | float) == 1.0000000000000003` holds: converting the
// two sides by different routes would round them to two different doubles. The
// spelling check carries the whole of the rejection: it is what refuses the
// exponent and the non-finite spellings `from_chars` would otherwise read. A valid
// spelling is never refused for its length — extra precision rounds, exactly as
// the literal grammar's does, and a magnitude outside the double's range is a
// range error from the conversion rather than a digit-count rule.
bool parse_double_strict(std::string_view text, double& out) noexcept {
    std::string_view body;
    if (!scan_decimal_spelling(text, body)) {
        return false;
    }
    const std::size_t point = body.find('.');
    // Two points are not a decimal. One is a fractional part, which may be empty
    // on either side: `"1."` and `".5"` are decimals.
    if (point != std::string_view::npos && body.find('.', point + 1) != std::string_view::npos) {
        return false;
    }
    // A point and a sign are not a number, so `"."` and `"-."` are refused rather
    // than read as zero.
    if (body.find_first_of("0123456789") == std::string_view::npos) {
        return false;
    }
    // A trailing point spells the value its digits already spell, and not every
    // `from_chars` grammar consumes it, so it is dropped here rather than left to
    // decide full consumption.
    std::string_view number = text;
    if (number.back() == '.') {
        number.remove_suffix(1);
    }
    // As above, one named buffer feeds both arguments.
    const char* first = number.data();
    const char* last = first + number.size();
    const auto result = std::from_chars(first, last, out);
    if (result.ec != std::errc{} || result.ptr != last) {
        return false;
    }
    return std::isfinite(out);
}

// Replaces every non-overlapping occurrence of `old` with `new`, which is what
// the spec's `replace` says. An empty `old` is refused rather than inserted
// between every character, because the subset gives no rule for it.
//
// A replacement longer than the text it replaces makes the result longer than the
// subject, so the result is metered against `ceiling` as it is built and the
// allocation stops there instead of after the whole substitution.
Evaluated replace_all(std::string_view subject, std::string_view old_text,
                      std::string_view new_text, std::size_t ceiling) {
    if (old_text.empty()) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    std::string out;
    out.reserve(std::min(subject.size(), ceiling));
    std::size_t cursor = 0;
    while (cursor <= subject.size()) {
        const std::size_t hit = subject.find(old_text, cursor);
        if (hit == std::string_view::npos) {
            if (out.size() + subject.size() - cursor > ceiling) {
                return Evaluated::fail(RenderStatus::kOutputTooLarge);
            }
            out.append(subject.substr(cursor));
            break;
        }
        if (out.size() + (hit - cursor) + new_text.size() > ceiling) {
            return Evaluated::fail(RenderStatus::kOutputTooLarge);
        }
        out.append(subject.substr(cursor, hit - cursor));
        out.append(new_text);
        cursor = hit + old_text.size();
    }
    return Evaluated::ok(TemplateValue::string(std::move(out)));
}

// Applies one allowlisted filter. The parser validates the name and the argument
// count; this checks the operand kinds, which the spec lists as rejections.
//
// `ceiling` is the largest result this filter may build. `append_text` bounds what
// reaches the document, and it is the only place that bound is enforced — but a
// filter builds its result on its own before any of it is appended, so without
// this an expanding template (`{{ "a" | replace("a", long_text) }}` over a long
// subject, or a `join` of a long list) allocates far past `max_output_bytes` and
// only then refuses. Refusing at construction is the same refusal, made before the
// memory is spent. A filter that can only shrink or reorder its subject — `trim`,
// `lower`, `upper` — is never refused by a ceiling its subject already fits.
Evaluated apply_filter(std::string_view name, const TemplateValue& subject,
                       const std::vector<TemplateValue>& arguments, std::size_t ceiling) {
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
            // Characters, not bytes: a code-point walk over the text, so the same
            // string answers the same count whatever it is written in. An empty
            // string decodes to zero characters, which is a count and not a refusal.
            std::vector<std::pair<std::size_t, std::size_t>> spans;
            if (!utf8_code_point_spans(subject.text(), spans)) {
                return Evaluated::fail(RenderStatus::kTypeMismatch);
            }
            return Evaluated::ok(TemplateValue::integer(static_cast<std::int64_t>(spans.size())));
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
            // The first or last *character*. Slicing one byte out of a multi-byte
            // sequence would return a fragment that is not a character and not
            // valid UTF-8, so the walk finds the code point and the slice takes
            // its whole span.
            std::vector<std::pair<std::size_t, std::size_t>> spans;
            if (!utf8_code_point_spans(subject.text(), spans)) {
                return Evaluated::fail(RenderStatus::kTypeMismatch);
            }
            const auto& [begin, length] = name == "first" ? spans.front() : spans.back();
            return Evaluated::ok(
                TemplateValue::string(std::string(subject.text().substr(begin, length))));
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
        out.reserve(ceiling);
        for (std::size_t i = 0; i < subject.elements().size(); ++i) {
            if (operand_kind(subject.elements()[i]) != OperandKind::kString) {
                return Evaluated::fail(RenderStatus::kTypeMismatch);
            }
            if (i != 0) {
                if (out.size() + separator.size() > ceiling) {
                    return Evaluated::fail(RenderStatus::kOutputTooLarge);
                }
                out.append(separator);
            }
            if (out.size() + subject.elements()[i].text().size() > ceiling) {
                return Evaluated::fail(RenderStatus::kOutputTooLarge);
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
        return replace_all(subject.text(), arguments[0].text(), arguments[1].text(), ceiling);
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
        return to_json(subject, 0, ceiling);
    }
    // Unreachable: the parser refuses every filter outside the allowlist.
    return Evaluated::fail(RenderStatus::kTypeMismatch);
}

// --- value relations -----------------------------------------------------------

// Equality, which the subset defines for every value kind. An integer and a
// float are different kinds but still comparable, so the numeric case is settled
// before the kind check; everything else must match kind exactly.
//
// Two integers are compared as integers, not widened to `double` first. A `double`
// has a 53-bit mantissa, so widening loses the low bits of anything past 2^53 and
// two different integers collapse onto one float: `9007199254740993 ==
// 9007199254740992` would answer true. Widening stays for the mixed case, where
// there is no narrower common type to compare in.
bool values_equal(const TemplateValue& left, const TemplateValue& right) {
    if (left.kind() == TemplateValue::Kind::kInteger &&
        right.kind() == TemplateValue::Kind::kInteger) {
        return left.integer() == right.integer();
    }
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
    // Two integers are ordered as integers. Widening them to `double` first would
    // order equal the values past 2^53 that this subset says are distinct, so the
    // widening stays reserved for the mixed case.
    if (left.kind() == TemplateValue::Kind::kInteger &&
        right.kind() == TemplateValue::Kind::kInteger) {
        const std::int64_t a = left.integer();
        const std::int64_t b = right.integer();
        out = a < b ? -1 : (a > b ? 1 : 0);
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

    // The room left under `max_output_bytes` for a result that is emitted as soon
    // as it is built. Metering such a result against the room left makes the
    // refusal cost one comparison rather than the allocation `append_text` would
    // refuse afterwards.
    std::size_t remaining_output() const noexcept {
        return limits_.max_output_bytes > out_.size()
                   ? static_cast<std::size_t>(limits_.max_output_bytes - out_.size())
                   : 0;
    }

    // The ceiling for a value built mid-expression, in the value's own unit:
    // bytes for a string, elements for a list. An intermediate value may be
    // reduced — by `length`, a comparison, `trim` — before any of it is emitted,
    // so the room left in the document is the wrong bound for it:
    // `(["a"] + ["b"]) | length` emits one byte however little room its list
    // needed. What an intermediate needs is a bound at all, so a hand-built AST
    // that shares subexpressions cannot double a value past memory. It is never
    // below the spec's provisional document ceiling nor the caller's, so nothing
    // that could legitimately reach the document is refused while it is still
    // being built — and `append_text` still bounds every byte that is emitted.
    std::size_t construction_ceiling() const noexcept {
        return static_cast<std::size_t>(
            std::max<std::uint64_t>(limits_.max_output_bytes, kTemplateMaxOutputBytes));
    }

    // One expression node. `depth` bounds recursion for an AST the parser never
    // saw, and every recursive call passes `depth + 1`. `to_output` marks an
    // expression whose result flows directly into the document: the root of an
    // `{{ ... }}` statement, or the selected arm of a conditional that does. A
    // condition never carries it, and neither does an operand a later operation
    // can reduce.
    Evaluated evaluate(std::uint32_t expression, std::uint32_t depth, bool to_output = false);

    Evaluated evaluate_list(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_dict(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_subscript(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_comparison(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_membership(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_boolean_op(const TemplateExpr& node, std::uint32_t depth);
    Evaluated evaluate_concat(const TemplateExpr& node, std::uint32_t depth, bool to_output);
    Evaluated evaluate_conditional(const TemplateExpr& node, std::uint32_t depth, bool to_output);
    Evaluated evaluate_filter(const TemplateExpr& node, std::uint32_t depth, bool to_output);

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
        Evaluated produced = evaluate(statement.expression, 0, /*to_output=*/true);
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
        Evaluated produced = evaluate(opening.expression, 0);
        if (produced.tag == Evaluated::Tag::kError) {
            return produced.status;
        }
        TemplateValue target = std::move(produced.value);
        const bool is_list = target.kind() == TemplateValue::Kind::kList;
        const bool is_string = target.kind() == TemplateValue::Kind::kString;
        if (!is_list && !is_string) {
            return RenderStatus::kNotIterable;
        }
        // Counted before the move: `target` holds the moved-out iterable. A string
        // is counted in code points, which is also the pass where a byte string
        // that does not decode is refused rather than bound a byte at a time.
        std::size_t passes = 0;
        if (is_list) {
            passes = target.elements().size();
        } else {
            // The count is the code points, which is also where a string that does
            // not decode is refused rather than bound a byte at a time. An empty
            // string decodes to zero passes, which is a loop that runs no body
            // rather than a refusal.
            std::vector<std::pair<std::size_t, std::size_t>> spans;
            if (!utf8_code_point_spans(target.text(), spans)) {
                return RenderStatus::kTypeMismatch;
            }
            passes = spans.size();
        }
        frame.target = std::move(target);
        frame.remaining = passes;
        frame.pass_offset = 0;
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
        // One code point per pass, so a multi-byte character binds as the whole
        // sequence rather than as one of its bytes. `pass_offset` carries the byte
        // position and advances by the width of the sequence it lands on, so a
        // string that mixes two- and three-byte code points still binds one whole
        // code point at a time. The setup pass proved the text decodes, so the walk
        // here cannot stop early.
        const std::size_t length = utf8_sequence_length(target.text(), frame.pass_offset);
        scopes_[frame.scope_index].value = TemplateValue::string(
            std::string(target.text().substr(frame.pass_offset, length)));
        frame.pass_offset += length;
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
        Evaluated condition = evaluate(branch.condition, 0);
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

Evaluated Renderer::evaluate(std::uint32_t expression, std::uint32_t depth, bool to_output) {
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
        return evaluate_concat(node, depth, to_output);
    case TemplateExprKind::kConditional:
        return evaluate_conditional(node, depth, to_output);
    case TemplateExprKind::kNot: {
        Evaluated operand = evaluate(child_of(node, 0), depth + 1);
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
        return evaluate_filter(node, depth, to_output);
    }
    return Evaluated::fail(RenderStatus::kTypeMismatch);
}

Evaluated Renderer::evaluate_list(const TemplateExpr& node, std::uint32_t depth) {
    std::vector<TemplateValue> elements;
    elements.reserve(node.children_count);
    for (std::uint32_t i = 0; i < node.children_count; ++i) {
        Evaluated item = evaluate(child_of(node, i), depth + 1);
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
        Evaluated key = evaluate(child_of(node, i), depth + 1);
        if (key.tag == Evaluated::Tag::kError) {
            return key;
        }
        // The parser refuses a key that is not a literal string, so this is the
        // second bound: a hand-built AST cannot smuggle in a key that nothing
        // could ever look up.
        if (key.value.kind() != TemplateValue::Kind::kString) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
        }
        Evaluated value = evaluate(child_of(node, i + 1), depth + 1);
        if (value.tag == Evaluated::Tag::kError) {
            return value;
        }
        entries.emplace_back(std::move(key.value), std::move(value.value));
    }
    return Evaluated::ok(TemplateValue::mapping(std::move(entries)));
}

Evaluated Renderer::evaluate_subscript(const TemplateExpr& node, std::uint32_t depth) {
    Evaluated subject = evaluate(child_of(node, 0), depth + 1);
    if (subject.tag == Evaluated::Tag::kError) {
        return subject;
    }
    Evaluated key = evaluate(child_of(node, 1), depth + 1);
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
    Evaluated left = evaluate(child_of(node, 0), depth + 1);
    if (left.tag == Evaluated::Tag::kError) {
        return left;
    }
    Evaluated right = evaluate(child_of(node, 1), depth + 1);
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
    Evaluated needle = evaluate(child_of(node, 0), depth + 1);
    if (needle.tag == Evaluated::Tag::kError) {
        return needle;
    }
    Evaluated haystack = evaluate(child_of(node, 1), depth + 1);
    if (haystack.tag == Evaluated::Tag::kError) {
        return haystack;
    }
    bool contains = false;
    if (haystack.value.kind() == TemplateValue::Kind::kList) {
        // Membership settles equality, and the subset has no rule for equality
        // across operand kinds — an integer and a float are different operand
        // kinds, so that pair is one the subset does not compare, and answering it
        // from a widening would be a rule the subset does not have. A same-kind
        // element that compares equal answers the question whatever else the list
        // holds, so the scan runs the whole list before any refusal: stopping at
        // the first unlike element would make `1 in [1, "other"]` and
        // `1 in ["other", 1]` disagree. Only a miss leans on every element having
        // been comparable, so an unlike element turns "not found" into a refusal
        // rather than a `false` the comparison would not have given.
        bool unlike_seen = false;
        for (const TemplateValue& element : haystack.value.elements()) {
            if (operand_kind(element) != operand_kind(needle.value)) {
                unlike_seen = true;
                continue;
            }
            if (values_equal(element, needle.value)) {
                contains = true;
                break;
            }
        }
        if (!contains && unlike_seen) {
            return Evaluated::fail(RenderStatus::kTypeMismatch);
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
    Evaluated left = evaluate(child_of(node, 0), depth + 1);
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
    Evaluated right = evaluate(child_of(node, 1), depth + 1);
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

Evaluated Renderer::evaluate_concat(const TemplateExpr& node, std::uint32_t depth,
                                    bool to_output) {
    Evaluated left = evaluate(child_of(node, 0), depth + 1);
    if (left.tag == Evaluated::Tag::kError) {
        return left;
    }
    Evaluated right = evaluate(child_of(node, 1), depth + 1);
    if (right.tag == Evaluated::Tag::kError) {
        return right;
    }
    // `+` is the one operator that builds a value larger than either operand, so
    // it is metered before the copy is made: a template that concatenates its way
    // past a ceiling is refused for the size it asked for, not for the memory it
    // spent asking. Which ceiling depends on where the result goes. A string that
    // flows directly into the document — the root of an `{{ ... }}` statement, or
    // a conditional arm selected for one — is emitted whole, so the room left
    // under `max_output_bytes` is its bound; anywhere else the result is an
    // intermediate that may be reduced before emission, so the construction
    // ceiling bounds it instead. A list is never emitted directly — `scalar_text`
    // refuses it — so its bound is always the construction ceiling, counted in
    // elements, the list's own unit.
    if (left.value.kind() == TemplateValue::Kind::kString &&
        right.value.kind() == TemplateValue::Kind::kString) {
        const std::size_t ceiling = to_output ? remaining_output() : construction_ceiling();
        if (left.value.text().size() + right.value.text().size() > ceiling) {
            return Evaluated::fail(RenderStatus::kOutputTooLarge);
        }
        return Evaluated::ok(TemplateValue::string(left.value.text() + right.value.text()));
    }
    if (left.value.kind() == TemplateValue::Kind::kList &&
        right.value.kind() == TemplateValue::Kind::kList) {
        std::vector<TemplateValue> elements = left.value.elements();
        if (elements.size() + right.value.elements().size() > construction_ceiling()) {
            return Evaluated::fail(RenderStatus::kOutputTooLarge);
        }
        elements.insert(elements.end(), right.value.elements().begin(), right.value.elements().end());
        return Evaluated::ok(TemplateValue::list(std::move(elements)));
    }
    // Numeric arithmetic is outside the subset, so `+` here is concatenation or
    // nothing; a number on either side is a mismatch rather than a sum.
    return Evaluated::fail(RenderStatus::kTypeMismatch);
}

Evaluated Renderer::evaluate_conditional(const TemplateExpr& node, std::uint32_t depth,
                                         bool to_output) {
    // The condition first, and then exactly one operand: the unselected one is
    // never evaluated, so a failing branch cannot fail the render.
    Evaluated condition = evaluate(child_of(node, 1), depth + 1);
    if (condition.tag == Evaluated::Tag::kError) {
        return condition;
    }
    bool flag = false;
    if (!require_boolean(condition.value, flag)) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    // The selected arm's value is the conditional's value unchanged, so whether
    // it flows to output is inherited. The condition above never emits.
    return evaluate(child_of(node, flag ? 0 : 2), depth + 1, to_output);
}

Evaluated Renderer::evaluate_filter(const TemplateExpr& node, std::uint32_t depth,
                                    bool to_output) {
    if (node.children_count == 0) {
        return Evaluated::fail(RenderStatus::kTypeMismatch);
    }
    Evaluated subject = evaluate(child_of(node, 0), depth + 1);
    if (subject.tag == Evaluated::Tag::kError) {
        return subject;
    }
    std::vector<TemplateValue> arguments;
    arguments.reserve(node.children_count - 1);
    for (std::uint32_t i = 1; i < node.children_count; ++i) {
        Evaluated argument = evaluate(child_of(node, i), depth + 1);
        if (argument.tag == Evaluated::Tag::kError) {
            return argument;
        }
        arguments.push_back(std::move(argument.value));
    }
    // A filter whose result flows directly into the document builds what is
    // emitted, so the room left under `max_output_bytes` bounds it; anywhere else
    // the result is an intermediate that may be reduced before emission, so the
    // construction ceiling bounds it instead.
    const std::size_t ceiling = to_output ? remaining_output() : construction_ceiling();
    return apply_filter(node.text, subject.value, arguments, ceiling);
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
    // A caller that hands in an `out` which is already at or past the ceiling — a
    // document assembled from several renders — leaves no room for this one, so it
    // is refused before any work rather than after the document has grown past it.
    if (limits.max_output_bytes < out.size()) {
        return RenderStatus::kOutputTooLarge;
    }
    Renderer renderer(ast, context, limits, out);
    const RenderStatus status = renderer.run();
    if (status != RenderStatus::kOk) {
        out.resize(prefix);
        return status;
    }
    return RenderStatus::kOk;
}

}  // namespace okaki::loader
