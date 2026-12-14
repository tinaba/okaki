// Conformance vector runner (tests/conformance harness, REF-008, A-5,
// design §14.2 conformance layer).
//
// A test-only executable the Python harness (`tests/conformance/
// run_conformance.py`) drives with one corpus input at a time. It implements
// no conformance logic of its own: it feeds the input to the same okaki_core
// entry points the engine uses and prints the terminal status so the harness
// can compare it against the vector's declared expectation.
//
// Protocol (documented in tests/conformance/README.md):
//
//   okaki_conformance_runner gguf <file>
//   okaki_conformance_runner template-parse <file>
//   okaki_conformance_runner template-render <template-file> <context-file>
//
// stdout is one status token line - `OK`, or the registered OKK-* code the
// status maps to - followed, for a successful `template-render`, by the
// rendered bytes verbatim. Exit code 0 means the pipeline ran; exit code 2
// means the runner itself could not run the input (bad usage, unreadable
// file, malformed context), which the harness treats as a failure, never a
// skip.
//
// The `gguf` subcommand runs the whole ingest path the loader will use -
// header, metadata block, tensor table with the alignment read back out of
// the metadata, then the model-summary extraction - mirroring the fuzz-lite
// driver, so a vector pins the composition and not one stage in isolation.
//
// The `template-render` context is a JSON object whose keys are the declared
// context variables (schema/templates/jinja-subset.yaml `context_variables`).
// The JSON surface exists because the corpus is YAML and the harness needs a
// lossless way to hand typed values (strings, numbers, booleans, nulls,
// lists, mappings) to the renderer; the parser below is deliberately minimal
// and bounded rather than a general JSON library.
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <span>
#include <system_error>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "okaki/chat_template.h"
#include "okaki/chat_template_render.h"
#include "okaki/gguf_metadata.h"
#include "okaki/gguf_reader.h"
#include "okaki/gguf_tensor_table.h"

namespace {

// --- bounded file read --------------------------------------------------------

bool read_file(const char* path, std::vector<std::uint8_t>& out) {
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) {
        return false;
    }
    out.clear();
    std::uint8_t buffer[65536];
    for (;;) {
        const std::size_t got = std::fread(buffer, 1, sizeof(buffer), file);
        out.insert(out.end(), buffer, buffer + got);
        if (got < sizeof(buffer)) {
            break;
        }
    }
    const bool failed = std::ferror(file) != 0;
    std::fclose(file);
    return !failed;
}

// --- GGUF ingest path ---------------------------------------------------------

// Reads `general.alignment` back out of the parsed metadata, the same way the
// fuzz-lite driver does: the tensor-table parser takes the alignment as a
// parameter precisely so key knowledge stays in one owner. The reference type
// for the key is uint32 (docs/references/gguf-spec.md); the reader widens it
// into the value's integer field, so the check is on the declared type, not
// the width of the stored value. A value under that key that is not a u32
// fails as kBadAlignment rather than falling back to the default: silently
// substituting a default is the kind of degradation the fail-closed policy
// refuses, and a wrong-typed alignment key is a malformed file.
okaki::loader::GgufStatus declared_alignment(
    const std::vector<okaki::loader::GgufMetadataEntry>& entries, std::uint64_t& out) {
    for (const okaki::loader::GgufMetadataEntry& entry : entries) {
        if (entry.key == "general.alignment") {
            if (entry.value.type != okaki::loader::GgufValueType::kUint32) {
                return okaki::loader::GgufStatus::kBadAlignment;
            }
            out = entry.value.integer;
            return okaki::loader::GgufStatus::kOk;
        }
    }
    out = okaki::loader::kDefaultGgufAlignment;
    return okaki::loader::GgufStatus::kOk;
}

okaki::loader::GgufStatus parse_ingest(std::span<const std::uint8_t> input) {
    okaki::loader::BoundedCursor cursor(input);
    const okaki::loader::ReadLimits limits =
        okaki::loader::limits_for_file_size(input.size());
    okaki::loader::GgufValueStore store(limits.metadata_values);

    okaki::loader::GgufHeader header;
    if (const okaki::loader::GgufStatus status =
            okaki::loader::parse_gguf_header(cursor, limits, header);
        status != okaki::loader::GgufStatus::kOk) {
        return status;
    }
    std::vector<okaki::loader::GgufMetadataEntry> entries;
    if (const okaki::loader::GgufStatus status = okaki::loader::parse_metadata_block(
            cursor, header.metadata_kv_count, limits, store, entries);
        status != okaki::loader::GgufStatus::kOk) {
        return status;
    }
    std::uint64_t alignment = 0;
    if (const okaki::loader::GgufStatus status = declared_alignment(entries, alignment);
        status != okaki::loader::GgufStatus::kOk) {
        return status;
    }
    okaki::loader::GgufTensorTable table;
    if (const okaki::loader::GgufStatus status = okaki::loader::parse_tensor_table(
            cursor, header.tensor_count,
            okaki::loader::tensor_limits_for_file_size(input.size()), alignment, table);
        status != okaki::loader::GgufStatus::kOk) {
        return status;
    }
    okaki::loader::GgufModelSummary summary;
    return okaki::loader::extract_model_summary(entries, summary);
}

int command_gguf(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "ERR usage: gguf <file>\n");
        return 2;
    }
    std::vector<std::uint8_t> input;
    if (!read_file(argv[2], input)) {
        std::fprintf(stderr, "ERR read: cannot read '%s'\n", argv[2]);
        return 2;
    }
    const okaki::loader::GgufStatus status = parse_ingest(input);
    const char* token =
        status == okaki::loader::GgufStatus::kOk
            ? "OK"
            : okaki::loader::gguf_status_error_code(status);
    if (token == nullptr) {
        std::fprintf(stderr, "ERR status: kOk without a token\n");
        return 2;
    }
    std::fputs(token, stdout);
    std::fputc('\n', stdout);
    return 0;
}

// --- minimal, bounded JSON for the render context ------------------------------

// The context a corpus vector hands the renderer. Bounded so a malformed
// vector file cannot drive the harness itself off any ceiling: nesting depth,
// total input size, and string length are all checked while parsing.
constexpr std::size_t kMaxJsonDepth = 32;
constexpr std::size_t kMaxJsonBytes = std::size_t{1024} * 1024;
constexpr std::uint32_t kMaxJsonChar = 0x10FFFFu;

class JsonError : public std::exception {
public:
    explicit JsonError(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    okaki::loader::TemplateValue parse() {
        if (text_.size() > kMaxJsonBytes) {
            throw JsonError("context exceeds the harness size bound");
        }
        skip_whitespace();
        okaki::loader::TemplateValue value = parse_value(0);
        skip_whitespace();
        if (position_ != text_.size()) {
            throw JsonError("trailing content after the JSON value");
        }
        return value;
    }

private:
    [[noreturn]] void fail(std::string_view message) const {
        throw JsonError(std::string(message) + " at offset " + std::to_string(position_));
    }

    void skip_whitespace() noexcept {
        while (position_ < text_.size()) {
            const char c = text_[position_];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
                break;
            }
            ++position_;
        }
    }

    bool consume(char expected) {
        if (position_ < text_.size() && text_[position_] == expected) {
            ++position_;
            return true;
        }
        return false;
    }

    okaki::loader::TemplateValue parse_value(std::size_t depth) {
        if (depth > kMaxJsonDepth) {
            throw JsonError("context nesting exceeds the harness depth bound");
        }
        if (position_ >= text_.size()) {
            fail("unexpected end of context");
        }
        switch (text_[position_]) {
            case '{': return parse_object(depth);
            case '[': return parse_array(depth);
            case '"': return okaki::loader::TemplateValue::string(parse_string());
            case 't':
                if (try_literal("true")) {
                    return okaki::loader::TemplateValue::boolean(true);
                }
                fail("invalid literal");
            case 'f':
                if (try_literal("false")) {
                    return okaki::loader::TemplateValue::boolean(false);
                }
                fail("invalid literal");
            case 'n':
                if (try_literal("null")) {
                    return okaki::loader::TemplateValue::null();
                }
                fail("invalid literal");
            default: return parse_number();
        }
    }

    bool try_literal(std::string_view literal) noexcept {
        if (text_.substr(position_, literal.size()) == literal) {
            position_ += literal.size();
            return true;
        }
        return false;
    }

    okaki::loader::TemplateValue parse_object(std::size_t depth) {
        ++position_;  // '{'
        std::vector<std::pair<okaki::loader::TemplateValue, okaki::loader::TemplateValue>> entries;
        skip_whitespace();
        if (consume('}')) {
            return okaki::loader::TemplateValue::mapping(std::move(entries));
        }
        for (;;) {
            skip_whitespace();
            if (position_ >= text_.size() || text_[position_] != '"') {
                fail("expected a string key");
            }
            std::string key = parse_string();
            for (const auto& entry : entries) {
                if (entry.first.kind() == okaki::loader::TemplateValue::Kind::kString &&
                    entry.first.text() == key) {
                    throw JsonError("duplicate context key '" + key + "'");
                }
            }
            skip_whitespace();
            if (!consume(':')) {
                fail("expected ':' after a key");
            }
            skip_whitespace();
            okaki::loader::TemplateValue value = parse_value(depth + 1);
            entries.emplace_back(
                okaki::loader::TemplateValue::string(std::move(key)), std::move(value));
            skip_whitespace();
            if (consume('}')) {
                return okaki::loader::TemplateValue::mapping(std::move(entries));
            }
            if (!consume(',')) {
                fail("expected ',' or '}' in an object");
            }
        }
    }

    okaki::loader::TemplateValue parse_array(std::size_t depth) {
        ++position_;  // '['
        std::vector<okaki::loader::TemplateValue> elements;
        skip_whitespace();
        if (consume(']')) {
            return okaki::loader::TemplateValue::list(std::move(elements));
        }
        for (;;) {
            skip_whitespace();
            elements.push_back(parse_value(depth + 1));
            skip_whitespace();
            if (consume(']')) {
                return okaki::loader::TemplateValue::list(std::move(elements));
            }
            if (!consume(',')) {
                fail("expected ',' or ']' in an array");
            }
        }
    }

    std::string parse_string() {
        ++position_;  // opening quote
        std::string out;
        while (position_ < text_.size()) {
            const char c = text_[position_];
            if (c == '"') {
                ++position_;
                return out;
            }
            if (c == '\\') {
                ++position_;
                parse_escape(out);
                continue;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                fail("unescaped control character in a string");
            }
            out.push_back(c);
            ++position_;
        }
        fail("unterminated string");
    }

    void parse_escape(std::string& out) {
        if (position_ >= text_.size()) {
            fail("unterminated escape");
        }
        const char c = text_[position_];
        ++position_;
        switch (c) {
            case '"': out.push_back('"'); return;
            case '\\': out.push_back('\\'); return;
            case '/': out.push_back('/'); return;
            case 'b': out.push_back('\b'); return;
            case 'f': out.push_back('\f'); return;
            case 'n': out.push_back('\n'); return;
            case 'r': out.push_back('\r'); return;
            case 't': out.push_back('\t'); return;
            case 'u': {
                std::uint32_t code_point = parse_hex4();
                // A high surrogate must be followed by a low one; the pair
                // encodes as one code point above U+FFFF.
                if (code_point >= 0xD800 && code_point <= 0xDBFF) {
                    if (position_ + 1 >= text_.size() || text_[position_] != '\\' ||
                        text_[position_ + 1] != 'u') {
                        fail("lone high surrogate");
                    }
                    position_ += 2;
                    const std::uint32_t low = parse_hex4();
                    if (low < 0xDC00 || low > 0xDFFF) {
                        fail("invalid surrogate pair");
                    }
                    code_point =
                        0x10000u + ((code_point - 0xD800u) << 10) + (low - 0xDC00u);
                } else if (code_point >= 0xDC00 && code_point <= 0xDFFF) {
                    fail("lone low surrogate");
                }
                append_utf8(out, code_point);
                return;
            }
            default: fail("invalid escape sequence");
        }
    }

    std::uint32_t parse_hex4() {
        if (position_ + 4 > text_.size()) {
            fail("truncated \\u escape");
        }
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[position_ + static_cast<std::size_t>(i)];
            std::uint32_t digit = 0;
            if (c >= '0' && c <= '9') {
                digit = static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                digit = static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                digit = static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                fail("invalid hex digit in a \\u escape");
            }
            value = (value << 4) | digit;
        }
        position_ += 4;
        if (value > kMaxJsonChar) {
            fail("code point out of range");
        }
        return value;
    }

    static void append_utf8(std::string& out, std::uint32_t code_point) noexcept {
        if (code_point < 0x80u) {
            out.push_back(static_cast<char>(code_point));
        } else if (code_point < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (code_point >> 6)));
            out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
        } else if (code_point < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (code_point >> 12)));
            out.push_back(static_cast<char>(0x80u | ((code_point >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (code_point >> 18)));
            out.push_back(static_cast<char>(0x80u | ((code_point >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((code_point >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
        }
    }

    // JSON has one number syntax; the subset's value domain splits it into
    // integers and floats, so a literal with a fraction or an exponent is a
    // float and anything else is an integer.
    okaki::loader::TemplateValue parse_number() {
        const std::size_t start = position_;
        if (position_ < text_.size() && text_[position_] == '-') {
            ++position_;
        }
        bool is_float = false;
        while (position_ < text_.size()) {
            const char c = text_[position_];
            if (c >= '0' && c <= '9') {
                ++position_;
            } else if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
                is_float = is_float || c == '.' || c == 'e' || c == 'E';
                ++position_;
            } else {
                break;
            }
        }
        const std::string_view token = text_.substr(start, position_ - start);
        if (token.empty() || token == "-") {
            fail("invalid number");
        }
        if (!is_float) {
            std::int64_t integer = 0;
            const auto* first = token.data();
            const auto* last = first + token.size();
            const auto result = std::from_chars(first, last, integer);
            if (result.ec != std::errc{} || result.ptr != last) {
                fail("integer out of range");
            }
            return okaki::loader::TemplateValue::integer(integer);
        }
        double real = 0.0;
        const auto* first = token.data();
        const auto* last = first + token.size();
        const auto result = std::from_chars(first, last, real);
        if (result.ec != std::errc{} || result.ptr != last) {
            fail("float out of range");
        }
        return okaki::loader::TemplateValue::real(real);
    }

    std::string_view text_;
    std::size_t position_ = 0;
};

// Builds the render context from the parsed JSON object. The JSON surface is
// the closed set of declared context variables: every key becomes a declared
// name, so a name the template reads but the vector did not provide is the
// renderer's kUnknownName, which is exactly what those vectors assert.
bool build_context(const okaki::loader::TemplateValue& root,
                   okaki::loader::TemplateContext& context) {
    if (root.kind() != okaki::loader::TemplateValue::Kind::kMapping) {
        return false;
    }
    for (const auto& entry : root.entries()) {
        if (entry.first.kind() != okaki::loader::TemplateValue::Kind::kString) {
            return false;
        }
        // The parser refuses duplicate keys, so `declare` cannot fail here;
        // a false would be a defect in this file, not in the vector.
        if (!context.declare(entry.first.text(), entry.second)) {
            return false;
        }
    }
    return true;
}

// --- chat-template subcommands --------------------------------------------------

int command_template_parse(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "ERR usage: template-parse <file>\n");
        return 2;
    }
    std::vector<std::uint8_t> data;
    if (!read_file(argv[2], data)) {
        std::fprintf(stderr, "ERR read: cannot read '%s'\n", argv[2]);
        return 2;
    }
    const std::string source(data.begin(), data.end());
    okaki::loader::TemplateAst ast;
    const okaki::loader::TemplateStatus status =
        okaki::loader::parse_chat_template(source, okaki::loader::TemplateLimits{}, ast);
    const char* token =
        status == okaki::loader::TemplateStatus::kOk
            ? "OK"
            : okaki::loader::template_status_error_code(status);
    if (token == nullptr) {
        std::fprintf(stderr, "ERR status: kOk without a token\n");
        return 2;
    }
    std::fputs(token, stdout);
    std::fputc('\n', stdout);
    return 0;
}

int command_template_render(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "ERR usage: template-render <template-file> <context-file>\n");
        return 2;
    }
    std::vector<std::uint8_t> data;
    if (!read_file(argv[2], data)) {
        std::fprintf(stderr, "ERR read: cannot read '%s'\n", argv[2]);
        return 2;
    }
    const std::string source(data.begin(), data.end());
    okaki::loader::TemplateAst ast;
    const okaki::loader::TemplateStatus parse_status =
        okaki::loader::parse_chat_template(source, okaki::loader::TemplateLimits{}, ast);
    if (parse_status != okaki::loader::TemplateStatus::kOk) {
        const char* token = okaki::loader::template_status_error_code(parse_status);
        if (token == nullptr) {
            std::fprintf(stderr, "ERR status: kOk without a token\n");
            return 2;
        }
        std::fputs(token, stdout);
        std::fputc('\n', stdout);
        return 0;
    }

    std::vector<std::uint8_t> context_data;
    if (!read_file(argv[3], context_data)) {
        std::fprintf(stderr, "ERR read: cannot read '%s'\n", argv[3]);
        return 2;
    }
    okaki::loader::TemplateValue context_root;
    try {
        context_root = JsonParser(std::string_view(
            reinterpret_cast<const char*>(context_data.data()), context_data.size()))
                           .parse();
    } catch (const JsonError& error) {
        std::fprintf(stderr, "ERR context: %s\n", error.what());
        return 2;
    }
    okaki::loader::TemplateContext context;
    if (!build_context(context_root, context)) {
        std::fprintf(stderr, "ERR context: expected a JSON object of declared names\n");
        return 2;
    }

    std::string output;
    const okaki::loader::RenderStatus status = okaki::loader::render_chat_template(
        ast, context, okaki::loader::RenderLimits{}, output);
    const char* token =
        status == okaki::loader::RenderStatus::kOk
            ? "OK"
            : okaki::loader::render_status_error_code(status);
    if (token == nullptr) {
        std::fprintf(stderr, "ERR status: kOk without a token\n");
        return 2;
    }
    std::fputs(token, stdout);
    std::fputc('\n', stdout);
    if (status == okaki::loader::RenderStatus::kOk) {
        std::fwrite(output.data(), 1, output.size(), stdout);
    }
    std::fflush(stdout);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    // The protocol writes rendered bytes verbatim after the status line, and a
    // text-mode stream would translate every LF into CRLF, so the harness's
    // byte-for-byte comparison would reject a correct render. A failed mode
    // switch means the protocol cannot be honoured, so it is a runner error.
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) {
        std::fprintf(stderr, "ERR stdout: cannot set binary mode\n");
        return 2;
    }
#endif
    if (argc >= 2) {
        const std::string_view command = argv[1];
        if (command == "gguf") {
            return command_gguf(argc, argv);
        }
        if (command == "template-parse") {
            return command_template_parse(argc, argv);
        }
        if (command == "template-render") {
            return command_template_render(argc, argv);
        }
    }
    std::fprintf(stderr,
                 "ERR usage: okaki_conformance_runner "
                 "gguf <file> | template-parse <file> | "
                 "template-render <template-file> <context-file>\n");
    return 2;
}