// Constrained-decoding tests (PR-048, RT-API-008): compile-before-first-token,
// enforce-or-reject, the bounded-subset refusals, and the runtime acceptance
// machine (feed + allowed_next).
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

#include "okaki/json_constraint.h"
#include "okaki/testing/assert_liveness.h"

using okaki::core::JsonConstraintMachine;
using okaki::core::JsonConstraintStatus;

namespace {

// Compiles, feeds one document, and signals end-of-document; returns true
// only when the compile succeeded and the machine accepted everything and
// completed.
bool accepts(const std::string& schema, const std::string& document) {
    const auto compiled = JsonConstraintMachine::compile(schema);
    if (compiled.status != JsonConstraintStatus::Ok) {
        return false;
    }
    for (const char c : document) {
        if (!compiled.machine->feed(static_cast<std::uint8_t>(c))) {
            return false;
        }
    }
    compiled.machine->finish();
    return compiled.machine->completed() && !compiled.machine->violated();
}

// Feeds one document and reports whether the machine latched a violation at
// some point (compile failure counts as rejected, not violated).
bool violates(const std::string& schema, const std::string& document, std::size_t stop_at = 0) {
    const auto compiled = JsonConstraintMachine::compile(schema);
    if (compiled.status != JsonConstraintStatus::Ok) {
        return false;
    }
    std::size_t i = 0;
    for (; i < document.size(); ++i) {
        if (stop_at != 0 && i + 1 == stop_at) {
            break;
        }
        if (!compiled.machine->feed(static_cast<std::uint8_t>(document[i]))) {
            return true;
        }
    }
    return compiled.machine->violated();
}

const char* kUserSchema =
    R"({"type":"object","properties":{"name":{"type":"string"},)"
    R"("age":{"type":"integer"}},"required":["name"],"additionalProperties":false})";

}  // namespace

int main() {
    if (okaki::testing::guard_assertions_are_live() != 0) {
        return 1;
    }

    // An empty schema object accepts any well-formed JSON document.
    {
        assert(accepts("{}", "true"));
        assert(accepts("{}", "null"));
        assert(accepts("{}", "42"));
        assert(accepts("{}", "\"text\""));
        assert(accepts("{}", "[1, 2, {\"a\": []}]"));
        assert(!accepts("{}", "{"));  // truncated document
        assert(!accepts("{}", "tru"));  // truncated literal
    }

    // Object schema: required, declared keys, additionalProperties false.
    {
        assert(accepts(kUserSchema, R"({"name":"ada","age":36})"));
        assert(accepts(kUserSchema, R"({"age":36,"name":"ada"})"));  // order-free
        assert(accepts(kUserSchema, R"({ "name" : "ada" })"));       // whitespace
        // Missing the required property is caught exactly at the closing brace.
        assert(violates(kUserSchema, R"({"age":36})"));
        // An undeclared key is rejected while the key is still being read.
        assert(violates(kUserSchema, R"({"other":1})"));
        // A type mismatch is rejected at the offending byte.
        assert(violates(kUserSchema, R"({"name":1})"));
        assert(violates(kUserSchema, R"({"name":"ada","age":"old"})"));
        // Integer type refuses fractions and exponents.
        assert(violates(kUserSchema, R"({"name":"ada","age":1.5})"));
        assert(violates(kUserSchema, R"({"name":"ada","age":1e3})"));
    }

    // Nested schemas: array of objects with typed members.
    {
        const char* schema = R"({"type":"object","properties":{"items":{"type":"array",)"
                             R"("items":{"type":"object","properties":{"id":{"type":"integer"}}}}}})";
        assert(accepts(schema, R"({"items":[{"id":1},{"id":2}]})"));
        assert(!accepts(schema, R"({"items":[{"id":"one"}]})"));
        assert(!accepts(schema, R"({"items":[1]})"));
        assert(!accepts(schema, R"({"items":{}})"));
    }

    // Enforce-or-reject at compile time: anything outside the documented
    // subset is refused before the first token with the registry code.
    {
        struct Rejected {
            const char* schema;
            JsonConstraintStatus status;
        };
        const Rejected cases[] = {
            {"not json", JsonConstraintStatus::InvalidJson},
            {"{", JsonConstraintStatus::InvalidJson},
            {"{\"type\":\"object\" trailing}", JsonConstraintStatus::InvalidJson},
            {"{\"type\":\"string\",\"pattern\":\"a*\"}", JsonConstraintStatus::UnsupportedConstruct},
            {"{\"type\":\"object\",\"properties\":{\"a\":{\"enum\":[1]}}}",
             JsonConstraintStatus::UnsupportedConstruct},
            {"{\"type\":\"object\",\"additionalProperties\":{\"type\":\"string\"}}",
             JsonConstraintStatus::UnsupportedConstruct},
            {"{\"type\":\"array\",\"items\":[{\"type\":\"string\"}]}",
             JsonConstraintStatus::UnsupportedConstruct},
            {"{\"type\":\"integer\",\"minimum\":1}", JsonConstraintStatus::UnsupportedConstruct},
            {"[1,2]", JsonConstraintStatus::InvalidSchema},
            {"{\"type\":\"object\",\"required\":[\"ghost\"]}", JsonConstraintStatus::InvalidSchema},
            {"{\"type\":\"string\",\"properties\":{\"a\":{}}}", JsonConstraintStatus::InvalidSchema},
            {"{\"type\":\"object\",\"properties\":{\"a\":{}},\"required\":\"a\"}",
             JsonConstraintStatus::InvalidSchema},
        };
        for (const auto& c : cases) {
            const auto compiled = JsonConstraintMachine::compile(c.schema);
            assert(compiled.status == c.status);
            assert(compiled.error_code == "OKK-SRV-CONSTRAINT-REJECTED");
            assert(!compiled.detail.empty());
            assert(compiled.machine == nullptr);
        }
    }

    // Bounds are enforced, not merely documented.
    {
        std::string oversized(64 * 1024 + 1, ' ');
        const auto big = JsonConstraintMachine::compile(oversized);
        assert(big.status == JsonConstraintStatus::LimitExceeded);
        assert(big.error_code == "OKK-SRV-CONSTRAINT-REJECTED");

        // 17 properties exceeds the documented bound of 16.
        std::string schema = R"({"type":"object","properties":{)";
        for (int i = 0; i < 17; ++i) {
            if (i != 0) {
                schema += ",";
            }
            schema += "\"p" + std::to_string(i) + "\":{\"type\":\"integer\"}";
        }
        schema += "}}";
        const auto many = JsonConstraintMachine::compile(schema);
        assert(many.status == JsonConstraintStatus::LimitExceeded);
    }

    // A number type accepts the full JSON numeric grammar.
    {
        const char* schema = R"({"type":"number"})";
        assert(accepts(schema, "0"));
        assert(accepts(schema, "-12.5"));
        assert(accepts(schema, "1e10"));
        assert(accepts(schema, "-7E-3"));
        assert(!accepts(schema, "01"));
        assert(!accepts(schema, "1."));
        assert(!accepts(schema, "+1"));
    }

    // Escapes inside string *text* are legal; in keys of an
    // additionalProperties:false object they are not.
    {
        const std::string doc_with_escapes = "\"a\\\"b\\\\c\\nA\"";
        assert(accepts(R"({"type":"string"})", doc_with_escapes));
        assert(violates(kUserSchema, "{\"na\\\"me\":1}"));
    }

    // allowed_next masks the byte set at each position.
    {
        const auto compiled = JsonConstraintMachine::compile(R"({"type":"string"})");
        assert(compiled.status == JsonConstraintStatus::Ok);
        auto mask = compiled.machine->allowed_next();
        assert(mask['"']);
        assert(!mask['1']);
        assert(!mask['{']);
        assert(mask[' ']);  // whitespace may precede the root value
        // After the opening quote: the closer, the escape, and printable text
        // bytes lead; an unescaped control byte does not.
        assert(compiled.machine->feed('"'));
        mask = compiled.machine->allowed_next();
        assert(mask['"']);
        assert(mask['\\']);
        assert(mask['a']);
        assert(mask['{']);  // '{' is ordinary text inside a string
        assert(!mask['\n']);
        assert(compiled.machine->feed('a'));
        assert(compiled.machine->feed('"'));
        assert(compiled.machine->completed());
        const auto done = compiled.machine->allowed_next();
        for (bool allowed : done) {
            assert(!allowed);
        }
    }

    // Whitespace between tokens is accepted by structural schemas.
    {
        const char* schema = R"({"type":"object","properties":{"a":{"type":"integer"}}})";
        assert(accepts(schema, "{ \"a\" : 1 }"));
    }

    // After completion no byte is acceptable, and a violation latches: later
    // feeds keep failing.
    {
        const auto compiled = JsonConstraintMachine::compile(R"({"type":"boolean"})");
        assert(compiled.machine->feed('t'));
        assert(compiled.machine->feed('r'));
        assert(compiled.machine->feed('u'));
        assert(compiled.machine->feed('e'));
        assert(compiled.machine->completed());
        assert(!compiled.machine->feed('x'));
        assert(compiled.machine->violated());

        const auto bad = JsonConstraintMachine::compile(R"({"type":"boolean"})");
        assert(!bad.machine->feed('x'));  // 'x' starts neither true nor false
        assert(bad.machine->violated());
        assert(!bad.machine->feed('t'));  // latched: everything stays refused
        assert(!bad.machine->feed('r'));
        assert(!bad.machine->feed('u'));
        assert(!bad.machine->feed('e'));
    }

    return 0;
}