#include "okaki/json_constraint.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <utility>

namespace okaki::core {

namespace {

constexpr std::size_t kMaxSchemaBytes = std::size_t{64} * 1024;
constexpr int kMaxSchemaDepth = 8;
constexpr int kMaxNodes = 64;
constexpr std::size_t kMaxProperties = 16;
constexpr int kMaxParseDepth = 32;

constexpr bool is_ws(std::uint8_t b) { return b == ' ' || b == '\t' || b == '\n' || b == '\r'; }
constexpr bool is_digit(std::uint8_t b) { return b >= '0' && b <= '9'; }
constexpr bool is_hex(std::uint8_t b) {
    return is_digit(b) || (b >= 'a' && b <= 'f') || (b >= 'A' && b <= 'F');
}

// ---- Bounded JSON parser (schema documents only) ------------------------
// Strict JSON with the documented bounds: no \u escapes, nesting <= 32,
// no trailing content. Numbers are validated but their value is unused.

struct JValue;

// Object members are boxed: libstdc++ (GCC 15, Linux clang-tidy gate)
// static_asserts on std::pair with an incomplete JValue, and a recursive
// pair member cannot name the incomplete type. The JMember wrapper keeps
// document order with the same ownership semantics.
struct JMember {
    std::string key;
    std::unique_ptr<JValue> value;
};

struct JValue {
    enum class Kind : std::uint8_t { Null, Bool, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    std::string str;
    std::vector<JValue> arr;
    std::vector<JMember> obj;  // document order
};

struct JsonParser {
    std::string_view text;
    std::size_t index = 0;
    std::string error;

    bool fail(const std::string& detail) {
        if (error.empty()) {
            error = detail;
        }
        return false;
    }

    void ws() {
        while (index < text.size() && is_ws(static_cast<std::uint8_t>(text[index]))) {
            ++index;
        }
    }

    bool parse(JValue& out) {
        ws();
        if (!value(out, 0)) {
            return false;
        }
        ws();
        if (index != text.size()) {
            return fail("trailing content after the schema document");
        }
        return true;
    }

    bool value(JValue& out, int depth) {
        if (depth > kMaxParseDepth) {
            return fail("schema nesting is too deep");
        }
        if (index >= text.size()) {
            return fail("unexpected end of schema");
        }
        const char c = text[index];
        switch (c) {
            case '{':
                return object(out, depth);
            case '[':
                return array(out, depth);
            case '"': {
                std::string s;
                if (!string(s)) {
                    return false;
                }
                out.kind = JValue::Kind::String;
                out.str = std::move(s);
                return true;
            }
            case 't':
                return literal(out, "true", JValue::Kind::Bool, true);
            case 'f':
                return literal(out, "false", JValue::Kind::Bool, false);
            case 'n':
                if (text.compare(index, 4, "null") != 0) {
                    return fail("invalid literal");
                }
                index += 4;
                out.kind = JValue::Kind::Null;
                return true;
            default:
                if (c == '-' || is_digit(static_cast<std::uint8_t>(c))) {
                    return number(out);
                }
                return fail(std::string("unexpected character '") + c + "' in schema");
        }
    }

    bool literal(JValue& out, const char* word, JValue::Kind kind, bool boolean) {
        const std::size_t len = std::string(word).size();
        if (text.compare(index, len, word) != 0) {
            return fail("invalid literal");
        }
        index += len;
        out.kind = kind;
        out.boolean = boolean;
        return true;
    }

    bool string(std::string& out) {
        if (text[index] != '"') {
            return fail("expected '\"'");
        }
        ++index;
        out.clear();
        for (;;) {
            if (index >= text.size()) {
                return fail("unterminated string");
            }
            const char c = text[index++];
            if (c == '"') {
                return true;
            }
            if (static_cast<std::uint8_t>(c) < 0x20) {
                return fail("unescaped control character in string");
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (index >= text.size()) {
                return fail("unterminated escape");
            }
            const char e = text[index++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: return fail("\\u escapes are not allowed in a schema");
            }
        }
    }

    bool number(JValue& out) {
        if (index < text.size() && text[index] == '-') {
            ++index;
        }
        if (index >= text.size() || !is_digit(static_cast<std::uint8_t>(text[index]))) {
            return fail("invalid number");
        }
        if (text[index] == '0') {
            ++index;
        } else {
            while (index < text.size() && is_digit(static_cast<std::uint8_t>(text[index]))) {
                ++index;
            }
        }
        if (index < text.size() && text[index] == '.') {
            ++index;
            if (index >= text.size() || !is_digit(static_cast<std::uint8_t>(text[index]))) {
                return fail("invalid number fraction");
            }
            while (index < text.size() && is_digit(static_cast<std::uint8_t>(text[index]))) {
                ++index;
            }
        }
        if (index < text.size() && (text[index] == 'e' || text[index] == 'E')) {
            ++index;
            if (index < text.size() && (text[index] == '+' || text[index] == '-')) {
                ++index;
            }
            if (index >= text.size() || !is_digit(static_cast<std::uint8_t>(text[index]))) {
                return fail("invalid number exponent");
            }
            while (index < text.size() && is_digit(static_cast<std::uint8_t>(text[index]))) {
                ++index;
            }
        }
        out.kind = JValue::Kind::String;  // number value is unused; shape is what matters
        out.str.clear();
        return true;
    }

    bool object(JValue& out, int depth) {
        ++index;  // '{'
        out.kind = JValue::Kind::Object;
        out.obj.clear();
        ws();
        if (index >= text.size()) {
            return fail("unterminated object");
        }
        if (text[index] == '}') {
            ++index;
            return true;
        }
        for (;;) {
            ws();
            if (index >= text.size() || text[index] != '"') {
                return fail("expected a property key");
            }
            std::string key;
            if (!string(key)) {
                return false;
            }
            ws();
            if (index >= text.size() || text[index] != ':') {
                return fail("expected ':'");
            }
            ++index;
            ws();
            JValue v;
            if (!value(v, depth + 1)) {
                return false;
            }
            for (const auto& existing : out.obj) {
                if (existing.key == key) {
                    return fail("duplicate property in the schema document");
                }
            }
            out.obj.push_back(JMember{std::move(key), std::make_unique<JValue>(std::move(v))});
            ws();
            if (index >= text.size()) {
                return fail("unterminated object");
            }
            if (text[index] == ',') {
                ++index;
                continue;
            }
            if (text[index] == '}') {
                ++index;
                return true;
            }
            return fail("expected ',' or '}'");
        }
    }

    bool array(JValue& out, int depth) {
        ++index;  // '['
        out.kind = JValue::Kind::Array;
        out.arr.clear();
        ws();
        if (index >= text.size()) {
            return fail("unterminated array");
        }
        if (text[index] == ']') {
            ++index;
            return true;
        }
        for (;;) {
            ws();
            JValue v;
            if (!value(v, depth + 1)) {
                return false;
            }
            out.arr.push_back(std::move(v));
            ws();
            if (index >= text.size()) {
                return fail("unterminated array");
            }
            if (text[index] == ',') {
                ++index;
                continue;
            }
            if (text[index] == ']') {
                ++index;
                return true;
            }
            return fail("expected ',' or ']'");
        }
    }
};

}  // namespace

// ---- Compiled schema tree ------------------------------------------------

struct JsonConstraintMachine::SchemaNode {
    enum class Type : std::uint8_t { Any, String, Integer, Number, Boolean, Null, Object, Array };
    Type type = Type::Any;
    std::vector<std::string> properties;                       // Object, declaration order
    std::vector<std::shared_ptr<const SchemaNode>> property_nodes;  // parallel to properties
    std::uint32_t required_mask = 0;                           // bit i <-> properties[i]
    bool additional_properties = true;
    std::shared_ptr<const SchemaNode> items;  // Array
};

// ---- Compile -------------------------------------------------------------

JsonConstraintMachine::CompileResult JsonConstraintMachine::compile(std::string_view schema_json) {
    CompileResult result;
    constexpr const char* kCode = "OKK-SRV-CONSTRAINT-REJECTED";

    if (schema_json.size() > kMaxSchemaBytes) {
        result.status = JsonConstraintStatus::LimitExceeded;
        result.error_code = kCode;
        result.detail = "schema document exceeds 64 KiB";
        return result;
    }

    JValue root;
    JsonParser parser{schema_json, 0, {}};
    if (!parser.parse(root)) {
        result.status = JsonConstraintStatus::InvalidJson;
        result.error_code = kCode;
        result.detail = parser.error;
        return result;
    }

    int node_count = 0;
    struct Fail {
        JsonConstraintStatus status = JsonConstraintStatus::InvalidSchema;
        std::string detail;
    };
    Fail fail;

    std::function<std::shared_ptr<const SchemaNode>(const JValue&, int)> build =
        [&](const JValue& v, int depth) -> std::shared_ptr<const SchemaNode> {
        if (!fail.detail.empty()) {
            return nullptr;  // an earlier failure in this compile is already recorded
        }
        if (depth > kMaxSchemaDepth) {
            fail.status = JsonConstraintStatus::LimitExceeded;
            fail.detail = "schema nesting exceeds the documented depth of 8";
            return nullptr;
        }
        if (v.kind != JValue::Kind::Object) {
            fail.status = JsonConstraintStatus::InvalidSchema;
            fail.detail = "every schema entry must be a JSON object";
            return nullptr;
        }
        auto node = std::make_shared<SchemaNode>();
        if (++node_count >= kMaxNodes) {
            fail.status = JsonConstraintStatus::LimitExceeded;
            fail.detail = "schema exceeds the documented node bound";
            return nullptr;
        }

        bool has_type = false;
        bool has_properties = false;
        bool has_items = false;
        bool has_addprops = false;

        // Pass 1: type / properties / additionalProperties / items.
        for (const auto& entry : v.obj) {
            const std::string& key = entry.key;
            const JValue& val = *entry.value;
            if (key == "type") {
                if (val.kind != JValue::Kind::String) {
                    fail.status = JsonConstraintStatus::InvalidSchema;
                    fail.detail = "'type' must be a string";
                    return nullptr;
                }
                const std::string& t = val.str;
                using Type = SchemaNode::Type;
                if (t == "string") node->type = Type::String;
                else if (t == "integer") node->type = Type::Integer;
                else if (t == "number") node->type = Type::Number;
                else if (t == "boolean") node->type = Type::Boolean;
                else if (t == "null") node->type = Type::Null;
                else if (t == "object") node->type = Type::Object;
                else if (t == "array") node->type = Type::Array;
                else {
                    fail.status = JsonConstraintStatus::UnsupportedConstruct;
                    fail.detail = "unsupported \"type\" value: " + t;
                    return nullptr;
                }
                has_type = true;
            } else if (key == "properties") {
                if (val.kind != JValue::Kind::Object) {
                    fail.status = JsonConstraintStatus::InvalidSchema;
                    fail.detail = "'properties' must be an object";
                    return nullptr;
                }
                if (val.obj.size() > kMaxProperties) {
                    fail.status = JsonConstraintStatus::LimitExceeded;
                    fail.detail = "more than 16 properties in one object";
                    return nullptr;
                }
                for (const auto& prop : val.obj) {
                    auto child = build(*prop.value, depth + 1);
                    if (!child) {
                        return nullptr;
                    }
                    node->properties.push_back(prop.key);
                    node->property_nodes.push_back(std::move(child));
                }
                has_properties = true;
            } else if (key == "additionalProperties") {
                if (val.kind != JValue::Kind::Bool) {
                    fail.status = JsonConstraintStatus::UnsupportedConstruct;
                    fail.detail = "additionalProperties supports the boolean form only";
                    return nullptr;
                }
                node->additional_properties = val.boolean;
                has_addprops = true;
            } else if (key == "items") {
                if (val.kind != JValue::Kind::Object) {
                    fail.status = JsonConstraintStatus::UnsupportedConstruct;
                    fail.detail = "items must be a single schema object; tuples are not supported";
                    return nullptr;
                }
                node->items = build(val, depth + 1);
                if (!node->items) {
                    return nullptr;
                }
                has_items = true;
            } else if (key == "required") {
                // Handled in pass 2 (required may reference properties declared later).
            } else {
                fail.status = JsonConstraintStatus::UnsupportedConstruct;
                fail.detail = "unsupported keyword: " + key;
                return nullptr;
            }
        }

        // Keyword/type consistency.
        if (has_type && node->type != SchemaNode::Type::Object && (has_properties || has_addprops)) {
            fail.status = JsonConstraintStatus::InvalidSchema;
            fail.detail = "'properties'/'additionalProperties' require type object";
            return nullptr;
        }
        if (has_type && node->type != SchemaNode::Type::Array && has_items) {
            fail.status = JsonConstraintStatus::InvalidSchema;
            fail.detail = "'items' requires type array";
            return nullptr;
        }
        if (!has_type) {
            if (has_properties || has_addprops) {
                node->type = SchemaNode::Type::Object;
            } else if (has_items) {
                node->type = SchemaNode::Type::Array;
            } else {
                node->type = SchemaNode::Type::Any;
            }
        }

        // Pass 2: required (names must be declared properties).
        for (const auto& entry : v.obj) {
            if (entry.key != "required") {
                continue;
            }
            const JValue& val = *entry.value;
            if (val.kind != JValue::Kind::Array) {
                fail.status = JsonConstraintStatus::InvalidSchema;
                fail.detail = "'required' must be an array of property names";
                return nullptr;
            }
            for (const auto& item : val.arr) {
                if (item.kind != JValue::Kind::String) {
                    fail.status = JsonConstraintStatus::InvalidSchema;
                    fail.detail = "'required' entries must be strings";
                    return nullptr;
                }
                bool found = false;
                for (std::size_t i = 0; i < node->properties.size(); ++i) {
                    if (node->properties[i] == item.str) {
                        node->required_mask |= 1u << i;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    fail.status = JsonConstraintStatus::InvalidSchema;
                    fail.detail = "required property '" + item.str + "' is not declared in properties";
                    return nullptr;
                }
            }
        }
        return node;
    };

    auto root_node = build(root, 0);
    if (!root_node) {
        result.status = fail.status;
        result.error_code = kCode;
        result.detail = fail.detail;
        return result;
    }

    result.status = JsonConstraintStatus::Ok;
    result.machine.reset(new JsonConstraintMachine(std::move(root_node)));
    return result;
}

// ---- Runtime -------------------------------------------------------------

bool JsonConstraintMachine::feed(std::uint8_t byte) {
    if (violated_) {
        return false;
    }
    bool reprocess = false;
    bool ok = feed_byte(byte, reprocess);
    while (ok && reprocess) {
        reprocess = false;
        ok = feed_byte(byte, reprocess);
    }
    return ok;
}

bool JsonConstraintMachine::violate(const std::string& detail) {
    if (!violated_) {
        violation_detail_ = detail;
    }
    violated_ = true;
    return false;
}

bool JsonConstraintMachine::end_value() {
    stack_.pop_back();
    if (stack_.empty()) {
        completed_ = true;
        return true;
    }
    Frame& parent = stack_.back();
    parent.stage =
        parent.kind == Frame::Kind::Object ? Frame::Stage::Sep : Frame::Stage::SepClose;
    return true;
}

bool JsonConstraintMachine::start_value(const SchemaNode* node, std::uint8_t byte) {
    const auto type = node != nullptr ? node->type : SchemaNode::Type::Any;
    auto push = [&](Frame::Kind kind) {
        Frame frame;
        frame.kind = kind;
        frame.stage = Frame::Stage::Text;
        stack_.push_back(std::move(frame));
        return true;
    };
    // The opening byte of a number was already consumed; advance the numeric
    // state machine past it so finish() sees a settled grammar stage.
    auto push_number = [&](bool integer_only) {
        bool ok = push(Frame::Kind::Number);
        stack_.back().integer_only = integer_only;
        stack_.back().num_stage =
            byte == '-'   ? Frame::NumStage::Minus
            : byte == '0' ? Frame::NumStage::IntZero
                          : Frame::NumStage::Int;
        return ok;
    };
    switch (type) {
        case SchemaNode::Type::Any:
            switch (byte) {
                case '{': {
                    Frame frame;
                    frame.kind = Frame::Kind::Object;
                    frame.stage = Frame::Stage::KeyOrClose;
                    stack_.push_back(std::move(frame));
                    return true;
                }
                case '[': {
                    Frame frame;
                    frame.kind = Frame::Kind::Array;
                    frame.stage = Frame::Stage::FirstOrClose;
                    stack_.push_back(std::move(frame));
                    return true;
                }
                case '"':
                    return push(Frame::Kind::String);
                case 't': {
                    // The opening byte was already consumed; the frame tracks
                    // the remaining bytes of the literal.
                    bool ok = push(Frame::Kind::Literal);
                    stack_.back().content = "true";
                    stack_.back().pos = 1;
                    return ok;
                }
                case 'f': {
                    bool ok = push(Frame::Kind::Literal);
                    stack_.back().content = "false";
                    stack_.back().pos = 1;
                    return ok;
                }
                case 'n': {
                    bool ok = push(Frame::Kind::Literal);
                    stack_.back().content = "null";
                    stack_.back().pos = 1;
                    return ok;
                }
                default:
                    if (byte == '-' || is_digit(byte)) {
                        return push_number(false);
                    }
                    violate("unexpected byte where a value must start");
                    return false;
            }
        case SchemaNode::Type::String:
            if (byte == '"') {
                return push(Frame::Kind::String);
            }
            violate("a string value must start with '\"'");
            return false;
        case SchemaNode::Type::Integer:
            if (byte == '-' || is_digit(byte)) {
                return push_number(true);
            }
            violate("an integer value must start with a digit or '-'");
            return false;
        case SchemaNode::Type::Number:
            if (byte == '-' || is_digit(byte)) {
                return push_number(false);
            }
            violate("a number value must start with a digit or '-'");
            return false;
        case SchemaNode::Type::Boolean:
            if (byte == 't' || byte == 'f') {
                bool ok = push(Frame::Kind::Literal);
                stack_.back().content = byte == 't' ? "true" : "false";
                stack_.back().pos = 1;
                return ok;
            }
            violate("a boolean value must start with 't' or 'f'");
            return false;
        case SchemaNode::Type::Null:
            if (byte == 'n') {
                bool ok = push(Frame::Kind::Literal);
                stack_.back().content = "null";
                stack_.back().pos = 1;
                return ok;
            }
            violate("a null value must start with 'n'");
            return false;
        case SchemaNode::Type::Object:
            if (byte == '{') {
                Frame frame;
                frame.kind = Frame::Kind::Object;
                frame.stage = Frame::Stage::KeyOrClose;
                frame.node = node;
                stack_.push_back(std::move(frame));
                return true;
            }
            violate("an object value must start with '{'");
            return false;
        case SchemaNode::Type::Array:
            if (byte == '[') {
                Frame frame;
                frame.kind = Frame::Kind::Array;
                frame.stage = Frame::Stage::FirstOrClose;
                frame.node = node;
                stack_.push_back(std::move(frame));
                return true;
            }
            violate("an array value must start with '['");
            return false;
    }
    violate("internal: unhandled node type");
    return false;
}

bool JsonConstraintMachine::feed_text(Frame& frame, std::uint8_t byte, bool& reprocess) {
    switch (frame.kind) {
        case Frame::Kind::String: {
            if (frame.hex_left > 0) {
                if (is_hex(byte)) {
                    --frame.hex_left;
                    return true;
                }
                violate("invalid \\u escape in text");
                return false;
            }
            if (frame.escape) {
                frame.escape = false;
                switch (byte) {
                    case '"': frame.content.push_back('"'); return true;
                    case '\\': frame.content.push_back('\\'); return true;
                    case '/': frame.content.push_back('/'); return true;
                    case 'b': frame.content.push_back('\b'); return true;
                    case 'f': frame.content.push_back('\f'); return true;
                    case 'n': frame.content.push_back('\n'); return true;
                    case 'r': frame.content.push_back('\r'); return true;
                    case 't': frame.content.push_back('\t'); return true;
                    case 'u':
                        frame.hex_left = 4;
                        return true;
                    default:
                        violate("invalid escape sequence in text");
                        return false;
                }
            }
            if (byte == '\\') {
                if (frame.key_mode) {
                    violate("escaped characters are not allowed in a property key when "
                            "additionalProperties is false");
                    return false;
                }
                frame.escape = true;
                return true;
            }
            if (byte == '"') {
                if (frame.key_mode) {
                    Frame& parent = stack_[stack_.size() - 2];
                    std::size_t found = 0;
                    bool ok = false;
                    for (std::size_t i = 0; i < parent.node->properties.size(); ++i) {
                        if (parent.node->properties[i] == frame.content) {
                            found = i;
                            ok = true;
                            break;
                        }
                    }
                    if (!ok) {
                        violate("property key is not declared (additionalProperties is false)");
                        return false;
                    }
                    parent.seen_mask |= 1u << found;
                    parent.key_index = found;
                    parent.stage = Frame::Stage::Colon;
                    stack_.pop_back();
                    return true;
                }
                // A key in a permissive object is unconstrained: after the
                // closing quote the parent object expects ':' like any other.
                if (frame.is_key) {
                    stack_.pop_back();
                    stack_.back().stage = Frame::Stage::Colon;
                    return true;
                }
                return end_value();
            }
            if (byte < 0x20) {
                violate("unescaped control character in string");
                return false;
            }
            frame.content.push_back(static_cast<char>(byte));
            if (frame.key_mode) {
                const std::string& seen = frame.content;
                bool prefix_ok = false;
                for (const std::string& name : stack_[stack_.size() - 2].node->properties) {
                    if (name.size() >= seen.size() && name.compare(0, seen.size(), seen) == 0) {
                        prefix_ok = true;
                        break;
                    }
                }
                if (!prefix_ok) {
                    violate("property key is not a prefix of any declared property");
                    return false;
                }
            }
            return true;
        }
        case Frame::Kind::Literal:
            if (frame.pos < frame.content.size() &&
                byte == static_cast<std::uint8_t>(frame.content[frame.pos])) {
                ++frame.pos;
                if (frame.pos == frame.content.size()) {
                    return end_value();
                }
                return true;
            }
            violate("literal mismatch");
            return false;
        case Frame::Kind::Number: {
            using NumStage = Frame::NumStage;
            switch (frame.num_stage) {
                case NumStage::Start:
                    if (byte == '-') {
                        frame.num_stage = NumStage::Minus;
                        return true;
                    }
                    if (is_digit(byte)) {
                        frame.num_stage = byte == '0' ? NumStage::IntZero : NumStage::Int;
                        return true;
                    }
                    break;
                case NumStage::Minus:
                    if (is_digit(byte)) {
                        frame.num_stage = byte == '0' ? NumStage::IntZero : NumStage::Int;
                        return true;
                    }
                    break;
                case NumStage::IntZero:
                    if (byte == '.') {
                        if (frame.integer_only) {
                            violate("an integer value cannot have a fraction");
                            return false;
                        }
                        frame.num_stage = NumStage::FracDot;
                        return true;
                    }
                    if (byte == 'e' || byte == 'E') {
                        if (frame.integer_only) {
                            violate("an integer value cannot have an exponent");
                            return false;
                        }
                        frame.num_stage = NumStage::Exp;
                        return true;
                    }
                    break;
                case NumStage::Int:
                    if (is_digit(byte)) {
                        return true;
                    }
                    if (byte == '.') {
                        if (frame.integer_only) {
                            violate("an integer value cannot have a fraction");
                            return false;
                        }
                        frame.num_stage = NumStage::FracDot;
                        return true;
                    }
                    if (byte == 'e' || byte == 'E') {
                        if (frame.integer_only) {
                            violate("an integer value cannot have an exponent");
                            return false;
                        }
                        frame.num_stage = NumStage::Exp;
                        return true;
                    }
                    break;
                case NumStage::FracDot:
                    if (is_digit(byte)) {
                        frame.num_stage = NumStage::Frac;
                        return true;
                    }
                    violate("expected a digit after '.'");
                    return false;
                case NumStage::Frac:
                    if (is_digit(byte)) {
                        return true;
                    }
                    if (byte == 'e' || byte == 'E') {
                        frame.num_stage = NumStage::Exp;
                        return true;
                    }
                    break;
                case NumStage::Exp:
                    if (byte == '+' || byte == '-') {
                        frame.num_stage = NumStage::ExpSign;
                        return true;
                    }
                    if (is_digit(byte)) {
                        frame.num_stage = NumStage::ExpDigits;
                        return true;
                    }
                    violate("expected a digit in the exponent");
                    return false;
                case NumStage::ExpSign:
                    if (is_digit(byte)) {
                        frame.num_stage = NumStage::ExpDigits;
                        return true;
                    }
                    violate("expected a digit in the exponent");
                    return false;
                case NumStage::ExpDigits:
                    if (is_digit(byte)) {
                        return true;
                    }
                    break;
            }
            // The byte ends the number: close the frame and re-dispatch the
            // byte in the parent context (it is not part of the number).
            if (!end_value()) {
                return false;
            }
            reprocess = true;
            return true;
        }
        default:
            violate("internal: text stage on a structural frame");
            return false;
    }
}

bool JsonConstraintMachine::feed_byte(std::uint8_t byte, bool& reprocess) {
    if (completed_) {
        violate("byte after the document is complete");
        return false;
    }
    if (stack_.empty()) {
        if (is_ws(byte)) {
            return true;
        }
        return start_value(root_.get(), byte);
    }
    Frame& frame = stack_.back();
    switch (frame.stage) {
        case Frame::Stage::Text:
            return feed_text(frame, byte, reprocess);
        case Frame::Stage::KeyOrClose:
            if (is_ws(byte)) {
                return true;
            }
            if (byte == '}') {
                if (frame.node != nullptr && (frame.node->required_mask & ~frame.seen_mask) != 0) {
                    violate("object is missing a required property");
                    return false;
                }
                return end_value();
            }
            if (byte == '"') {
                Frame key;
                key.kind = Frame::Kind::String;
                key.stage = Frame::Stage::Text;
                key.is_key = true;
                key.key_mode = frame.node != nullptr && !frame.node->additional_properties;
                stack_.push_back(std::move(key));
                return true;
            }
            violate("expected a property key or '}'");
            return false;
        case Frame::Stage::Colon:
            if (is_ws(byte)) {
                return true;
            }
            if (byte == ':') {
                frame.stage = Frame::Stage::KeyValue;
                return true;
            }
            violate("expected ':'");
            return false;
        case Frame::Stage::KeyValue:
            if (is_ws(byte)) {
                return true;
            }
            {
                const SchemaNode* child = nullptr;
                if (frame.node != nullptr && frame.key_index < frame.node->properties.size()) {
                    child = frame.node->property_nodes[frame.key_index].get();
                }
                return start_value(child, byte);
            }
        case Frame::Stage::Sep:
            if (is_ws(byte)) {
                return true;
            }
            if (byte == ',') {
                frame.stage = Frame::Stage::KeyOrClose;
                return true;
            }
            if (byte == '}') {
                if (frame.node != nullptr && (frame.node->required_mask & ~frame.seen_mask) != 0) {
                    violate("object is missing a required property");
                    return false;
                }
                return end_value();
            }
            violate("expected ',' or '}'");
            return false;
        case Frame::Stage::FirstOrClose:
            if (is_ws(byte)) {
                return true;
            }
            if (byte == ']') {
                return end_value();
            }
            {
                const SchemaNode* item =
                    frame.node != nullptr && frame.node->items != nullptr ? frame.node->items.get()
                                                                          : nullptr;
                return start_value(item, byte);
            }
        case Frame::Stage::SepClose:
            if (is_ws(byte)) {
                return true;
            }
            if (byte == ',') {
                frame.stage = Frame::Stage::FirstOrClose;
                return true;
            }
            if (byte == ']') {
                return end_value();
            }
            violate("expected ',' or ']'");
            return false;
        default:
            violate("internal: unhandled stage");
            return false;
    }
}

void JsonConstraintMachine::finish() {
    if (violated_ || completed_) {
        return;
    }
    if (stack_.empty()) {
        completed_ = true;
        return;
    }
    Frame& top = stack_.back();
    const bool number_settled =
        top.kind == Frame::Kind::Number &&
        (top.num_stage == Frame::NumStage::Int || top.num_stage == Frame::NumStage::IntZero ||
         top.num_stage == Frame::NumStage::Frac || top.num_stage == Frame::NumStage::ExpDigits);
    // A literal whose last byte was fed is complete; it has no terminator byte.
    const bool literal_settled =
        top.kind == Frame::Kind::Literal && top.pos == top.content.size();
    if (number_settled || literal_settled) {
        stack_.pop_back();
    } else if (top.kind == Frame::Kind::Number) {
        violate("the document ended inside an incomplete number");
        return;
    }
    if (stack_.empty()) {
        completed_ = true;
        return;
    }
    violate("the document ended inside an open token");
}

bool JsonConstraintMachine::probe(std::uint8_t byte) const {
    JsonConstraintMachine copy(root_);
    copy.stack_ = stack_;
    copy.completed_ = completed_;
    copy.violated_ = violated_;
    return copy.feed(byte);
}

std::vector<bool> JsonConstraintMachine::allowed_next() const {
    std::vector<bool> mask(256, false);
    if (completed_ || violated_) {
        return mask;
    }
    for (int b = 0; b < 256; ++b) {
        mask[b] = probe(static_cast<std::uint8_t>(b));
    }
    return mask;
}

}  // namespace okaki::core