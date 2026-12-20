// Grammar/JSON-Schema constrained decoding (design §3.2 `sample`, §7.3,
// §16 OD-2 JSON-Schema-first ruling; RT-API-008): a bounded JSON-Schema
// subset compiled, **before the first token**, into an incremental
// byte-level acceptance machine. Enforce-or-reject: a schema that is
// malformed, outside the documented subset, or over the documented bounds is
// rejected before generation with OKK-SRV-CONSTRAINT-REJECTED - there is no
// degraded "best effort" path and no silent widening.
//
// Documented supported subset (everything else is refused at compile time):
//   keywords   type (one of string/integer/number/boolean/null/object/array),
//              properties, required, additionalProperties (boolean only),
//              items (a single schema; no tuples)
//   bounds     schema document <= 64 KiB and syntactically valid JSON without
//              \u escapes; schema nesting depth <= 8; <= 64 compiled nodes;
//              <= 16 properties per object; required names must be declared
//   keys       with additionalProperties false, property keys must be plain
//              (unescaped) declared names; duplicates are allowed
// Numeric bounds (minimum/maximum), pattern, length limits, enum, tuple
// items, schema-valued additionalProperties, and type unions are NOT in the
// subset: a request using them is rejected before generation (OD-2: extend
// only with measured demand, behind an ARC-005-style gate).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace okaki::core {

enum class JsonConstraintStatus : std::uint8_t {
    Ok,
    InvalidJson,         // the schema document is not valid JSON (or uses \u)
    InvalidSchema,       // valid JSON, but not a usable schema in the subset
    UnsupportedConstruct,  // a keyword or shape outside the documented subset
    LimitExceeded,       // over a documented bound (size, depth, properties)
};

// Incremental acceptance machine over the UTF-8 bytes of one JSON document.
// The caller (inference layer) queries allowed_next() at every generation
// step and masks the sampled token set accordingly; feed() advances the
// machine once a byte is committed. Once feed() returns false, or allowed_next()
// is empty before completion, the constraint is unsatisfiable and the request
// fails closed.
class JsonConstraintMachine {
public:
    struct CompileResult {
        JsonConstraintStatus status = JsonConstraintStatus::InvalidSchema;
        // Registry code name on failure ("OKK-SRV-CONSTRAINT-REJECTED"),
        // empty on success.
        std::string error_code;
        // Human-readable compile detail (never a client contract), empty on
        // success.
        std::string detail;
        std::unique_ptr<JsonConstraintMachine> machine;
    };

    // Compiles the schema before any generation happens. A non-Ok result
    // means the request must be rejected before the first token (RT-API-008).
    static CompileResult compile(std::string_view schema_json);

    // Consumes one byte of generated text. Returns false when the byte
    // violates the constraint or arrives after completion; the machine then
    // latches and refuses everything.
    bool feed(std::uint8_t byte);

    // The 256-entry set of bytes that keep the document acceptable. All-false
    // when completed, violated, or the constraint admits nothing here.
    std::vector<bool> allowed_next() const;

    // Signals end-of-document from the inference layer. A root-level number
    // (the one token class without a terminator byte) completes here; a
    // document that ends inside an open token or literal is a violation.
    // No-op after completion or a violation.
    void finish();

    // True when the root value is complete: no further byte is acceptable.
    bool completed() const noexcept { return completed_; }
    // True after a violation or post-completion byte.
    bool violated() const noexcept { return violated_; }
    // One clause describing a violation, for diagnostics only.
    const std::string& violation_detail() const noexcept { return violation_detail_; }

private:
    struct SchemaNode;

    // One open token in the acceptance stack.
    struct Frame {
        enum class Kind : std::uint8_t { Object, Array, String, Literal, Number };
        enum class Stage : std::uint8_t { KeyOrClose, Colon, KeyValue, Sep, FirstOrClose, SepClose, Text };
        enum class NumStage : std::uint8_t { Start, Minus, IntZero, Int, FracDot, Frac, Exp, ExpSign, ExpDigits };
        Kind kind = Kind::Object;
        Stage stage = Stage::KeyOrClose;
        const SchemaNode* node = nullptr;  // Object/Array; null means unconstrained "any"
        // Object bookkeeping
        std::uint32_t seen_mask = 0;
        std::size_t key_index = 0;
        // String bookkeeping (String frames; Literal reuses `content` as the word)
        bool is_key = false;     // frame is an object property key, not a value
        bool key_mode = false;   // key is constrained by declared properties
        bool escape = false;
        std::uint8_t hex_left = 0;
        std::string content;
        std::size_t pos = 0;
        // Number bookkeeping
        NumStage num_stage = NumStage::Start;
        bool integer_only = false;
    };

    explicit JsonConstraintMachine(std::shared_ptr<const SchemaNode> root) : root_(std::move(root)) {}

    // Byte dispatch for the contexts above; returns false on violation.
    // `reprocess` is set when the byte finished a token (a number terminated
    // by a non-number byte) and must be dispatched again in the parent
    // context without being consumed twice.
    bool feed_byte(std::uint8_t byte, bool& reprocess);
    // Starts a value of the given node type with `byte` (pushes a frame or
    // latches a violation).
    bool start_value(const SchemaNode* node, std::uint8_t byte);
    // Continues an open String/Literal/Number token.
    bool feed_text(Frame& frame, std::uint8_t byte, bool& reprocess);
    // Pops the completed top frame and updates the parent context (or marks
    // the document completed).
    bool end_value();
    // Dry-run one byte on a copy; used to build the allowed_next mask.
    bool probe(std::uint8_t byte) const;
    // Marks the machine violated; returns false so call sites can short-circuit.
    bool violate(const std::string& detail);

    std::shared_ptr<const SchemaNode> root_;
    std::vector<Frame> stack_;
    bool completed_ = false;
    bool violated_ = false;
    std::string violation_detail_;
};

}  // namespace okaki::core