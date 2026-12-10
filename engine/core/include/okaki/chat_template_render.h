// Chat-template subset rendering (PR-026b, TF-02, design §7.3 module `loader`).
//
// The second half of the chat-template pair. `parse_chat_template` decides which
// templates exist at all; this file decides what an admitted template *emits*,
// and it does so under the same fail-closed rules: a template is rendered or it
// produces a status, never a plausible-looking approximation.
//
// Three rules shape the design:
//
//   * The context is explicit and closed. A caller builds a `TemplateContext`
//     from the declared context variables in
//     schema/templates/jinja-subset.yaml plus the one name each `{% for %}`
//     binds, and a name that is not in it is a render error rather than an empty
//     string. That is what keeps the parser's `kUnsupportedName` refusal true at
//     run time too: an admitted template can still fail, but it can never
//     silently resolve to nothing.
//   * Evaluation is bounded. Statements run on an explicit work stack, and
//     expression recursion carries its own depth counter, so a hand-built AST
//     that never went through the parser cannot walk evaluation off the stack.
//   * Every output path is bounded. `RenderLimits::max_output_bytes` is checked
//     before any bytes are appended, and every operation that builds a value
//     larger than its operands — `replace`, `join`, `tojson`, `+` — is metered
//     against the room left under the ceiling before it copies, so a refusal costs
//     one comparison rather than an allocation.
//
// Scope: rendering only. This module does not decide whether a name, filter or
// statement is in the subset; it only reports what it cannot render.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "okaki/chat_template.h"

namespace okaki::loader {

// --- ceiling (schema/templates/jinja-subset.yaml `limits.max_output_bytes`) ---
//
// The spec's provisional value. Like `TemplateLimits`, a caller passes its own
// copy so a test can prove the ceiling fires instead of trusting the constant.
constexpr std::uint64_t kTemplateMaxOutputBytes = 1048576;

struct RenderLimits {
    std::uint64_t max_output_bytes = kTemplateMaxOutputBytes;
};

// Render-side failures. Each one maps onto an already-registered code in
// schema/errors.yaml, so this enum adds no registry entry, and two of them follow
// the parser's own mapping for the same condition — an escape outside the subset
// is unsupported rather than malformed, and nesting past a ceiling is a limit
// rather than a malformed template. So one construct is reported the same way
// whichever half of the pair found it:
//
//   kUnknownName, kMissingKey, kNotIterable, kShadowedName,
//   kBadStringEscape                                   -> OKK-TPL-UNSUPPORTED
//   kTypeMismatch                                     -> OKK-TPL-MALFORMED
//   kOutputTooLarge, kTooDeep                         -> OKK-TPL-LIMIT
//
// `kTypeMismatch` covers operands that do not form a well-formed expression
// under the subset: arithmetic on numbers, ordering a list, a non-boolean where
// the subset requires a boolean. It is malformed rather than unsupported because
// the construct is in the subset but its operands are not.
//
// The four context failures stay separate statuses rather than collapsing into
// one, because the runbook treats them differently and `render_status_name` is
// what the operator reads:
//
//   * `kUnknownName` — the template asks for a name the context does not carry,
//     which is what the API profile never supplies for this model.
//   * `kMissingKey` — a subscript whose key the mapping does not hold, which the
//     subset requires to be an error rather than an empty-string substitution.
//   * `kNotIterable` — a `{% for %}` target that is neither a list nor a string.
//   * `kShadowedName` — a `{% for %}` variable that would shadow a declared
//     context variable. The parser admits the construct, since a declared context
//     variable is a resolvable name, so this status is where the disagreement is
//     caught: rebinding the name to a different value is the one thing the closed
//     context cannot allow.
enum class RenderStatus : std::uint8_t {
    kOk = 0,
    kUnknownName,
    kMissingKey,
    kNotIterable,
    kShadowedName,
    kTypeMismatch,
    kOutputTooLarge,
    kTooDeep,
    kBadStringEscape,
};

const char* render_status_name(RenderStatus status) noexcept;

// The registered code (`schema/errors.yaml`) an operator is shown for a
// failure, or `nullptr` for kOk.
const char* render_status_error_code(RenderStatus status) noexcept;

// --- context ------------------------------------------------------------------

// The value model. It mirrors the subset's value domain exactly: a string, an
// integer, a float, a boolean, null, a list, or a mapping with insertion-ordered
// keys. There is no numeric-arithmetic path in the subset, so there is nothing
// else to represent.
class TemplateValue {
public:
    enum class Kind : std::uint8_t {
        kNull = 0,
        kString,
        kInteger,
        kFloat,
        kBoolean,
        kList,
        kMapping,
    };

    TemplateValue() = default;

    // Factories. Each one sets the kind, so a partially-built value is not
    // representable: `set_real` does not silently become an integer.
    static TemplateValue null() noexcept {
        TemplateValue value;
        value.kind_ = Kind::kNull;
        return value;
    }

    static TemplateValue string(std::string text) noexcept {
        TemplateValue value;
        value.kind_ = Kind::kString;
        value.text_ = std::move(text);
        return value;
    }

    static TemplateValue integer(std::int64_t number) noexcept {
        TemplateValue value;
        value.kind_ = Kind::kInteger;
        value.integer_ = number;
        return value;
    }

    static TemplateValue real(double number) noexcept {
        TemplateValue value;
        value.kind_ = Kind::kFloat;
        value.real_ = number;
        return value;
    }

    static TemplateValue boolean(bool flag) noexcept {
        TemplateValue value;
        value.kind_ = Kind::kBoolean;
        value.boolean_ = flag;
        return value;
    }

    static TemplateValue list(std::vector<TemplateValue> elements) noexcept {
        TemplateValue value;
        value.kind_ = Kind::kList;
        value.elements_ = std::move(elements);
        return value;
    }

    // Takes ownership of the pairs as given. A mapping keeps insertion order, so
    // `tojson` and `attribute` lookups are reproducible rather than hash-ordered.
    static TemplateValue mapping(std::vector<std::pair<TemplateValue, TemplateValue>> entries) noexcept;

    Kind kind() const noexcept {
        return kind_;
    }

    const std::string& text() const noexcept {
        return text_;
    }

    std::int64_t integer() const noexcept {
        return integer_;
    }

    double real() const noexcept {
        return real_;
    }

    bool boolean() const noexcept {
        return boolean_;
    }

    const std::vector<TemplateValue>& elements() const noexcept {
        return elements_;
    }

    // A mapping's entries in insertion order: `entries()[i]` is the i-th
    // key/value pair. `entries()[i].first` is a string key, `entries()[i].second`
    // the value.
    const std::vector<std::pair<TemplateValue, TemplateValue>>& entries() const noexcept {
        return entries_;
    }

private:
    Kind kind_ = Kind::kNull;
    std::string text_;
    std::int64_t integer_ = 0;
    double real_ = 0.0;
    bool boolean_ = false;
    std::vector<TemplateValue> elements_;
    std::vector<std::pair<TemplateValue, TemplateValue>> entries_;
};

// The names a template may read.
//
// A context owns its values and borrows only the names, so a caller may build it
// from string literals or from a buffer that outlives the context. `declare`
// refuses a duplicate name: two declarations of one name would make resolution
// depend on declaration order, which is not something a template should be able
// to observe.
//
// Loop bindings are deliberately *not* part of this type. They are render-time
// state that changes per iteration, and putting them here would make rendering
// mutate the caller's context. `Renderer` keeps its own scope stack instead, so
// a context can be reused across renders and across threads.
class TemplateContext {
public:
    // Declares `name` with `value`. Returns false when the name is already
    // declared, which the caller treats as a bug rather than a render failure.
    bool declare(std::string_view name, TemplateValue value);

    // Looks a name up, or null when the context does not carry it.
    //
    // The pointer is into the context's own storage and stays valid until the
    // next `declare`, so a caller must not hold it across one.
    const TemplateValue* lookup(std::string_view name) const noexcept;

    // The value a mapping holds for `key`. `key` must be a string, which is what
    // a dict literal guarantees; anything else is not a key and finds nothing.
    static const TemplateValue* find_key(const TemplateValue& mapping, const TemplateValue& key) noexcept;

    std::size_t declared_count() const noexcept {
        return declared_.size();
    }

private:
    // A declared name. The name borrows the caller's buffer; the value is owned.
    struct Declared {
        std::string_view name;
        TemplateValue value;
    };

    std::vector<Declared> declared_;
};

// --- rendering ----------------------------------------------------------------

// Renders `ast` against `context` and appends the result to `out`.
//
// On any status other than kOk, `out` is left exactly as it was: a partially
// rendered prompt is not a prompt, and a caller must be able to discard the
// attempt without having to truncate anything it did not write.
//
// `out` is appended to rather than cleared, so a caller that renders several
// documents into one buffer keeps them in order; pass a fresh `std::string` for
// one document. The byte ceiling is measured against the total length of `out`,
// not just this call's contribution, because the bound that matters is the size
// of the document that reaches the model.
RenderStatus render_chat_template(const TemplateAst& ast, const TemplateContext& context,
                                  const RenderLimits& limits, std::string& out);

}  // namespace okaki::loader