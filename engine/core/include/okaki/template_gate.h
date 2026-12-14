// Template support gate (PR-026c, TF-02 / RT-ADM-002, design §7.3).
//
// Registration-time admission for a model's chat template, in two steps:
//
//   1. Family gate. schema/templates/support-matrix.yaml maps a GGUF
//      `general.architecture` value to whether okaki has sampled that family's
//      published templates against the subset. A family that is absent from
//      the matrix, or present but not `supported`, is rejected fail-closed
//      with OKK-TPL-FAMILY-UNSUPPORTED — there is no runtime flag that
//      admits an unsampled family.
//   2. Subset gate. An admitted family still parses its template under the
//      versioned subset (schema/templates/jinja-subset.yaml) via
//      `parse_chat_template`; every non-kOk status becomes a rejection that
//      carries the parser's registered code. Nothing is approximated.
//
// The verdict also carries `chat_template_digest`: SHA-256 (OD-9, requirements
// §13.1) of the template bytes exactly as the model declared them — the same
// bytes `gguf_metadata` hands over verbatim — in the 64 lower-case hex form
// the model manifest uses. The digest is computed for every verdict, including
// rejections, because the audit log records the code together with the digest.
//
// This is pure logic like `compat_eval`: the YAML text is injected, so the
// whole gate is unit-testable without a model file or a GPU. Persistence of
// the verdict and its digest is the control-plane registration store's job
// (OD-7), not this module's.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace okaki::core {

// The subset spec version this engine implements. A matrix that declares any
// other subset_version describes a contract the engine has not implemented,
// so parsing the matrix fails closed rather than guessing compatibility.
inline constexpr std::string_view kTemplateGateSubsetVersion = "1.0.0";

// One row of schema/templates/support-matrix.yaml `families`. `status` is
// kept verbatim: the gate admits only "supported" and treats every other
// known value ("awaiting-corpus") as a rejection, so a data edit can never
// accidentally widen admission.
struct TemplateFamilyRow {
    std::string id;      // GGUF `general.architecture` value
    std::string status;  // "supported" | "awaiting-corpus"
};

class TemplateSupportMatrix {
  public:
    const std::vector<TemplateFamilyRow>& families() const { return families_; }
    void add_family(TemplateFamilyRow row) { families_.push_back(std::move(row)); }

  private:
    std::vector<TemplateFamilyRow> families_;
};

// Parses the support-matrix YAML text and re-checks, in the engine, exactly
// the invariants the gate depends on: the declared subset_version matches
// `kTemplateGateSubsetVersion`, `families` is a non-empty list of rows with a
// unique known status, a `supported` row records sampled templates, and
// `fail_closed.lossy_approximation_allowed` is false. Returns false with a
// one-line `error` otherwise; scripts/validate_matrix.py is the structural
// gate, and this is the runtime fail-closed mirror.
bool parse_template_support_matrix(std::string_view yaml_text,
                                   TemplateSupportMatrix* out, std::string* error);

enum class TemplateGateOutcome : std::uint8_t {
    // Family admitted and template parsed within the subset.
    Admitted,
    // Family absent from the matrix or not `supported` (OKK-TPL-FAMILY-UNSUPPORTED).
    RejectedFamily,
    // Family admitted but the template tripped the subset parser (the parser's
    // registered OKK-TPL-* code).
    RejectedTemplate,
};

struct TemplateGateVerdict {
    TemplateGateOutcome outcome = TemplateGateOutcome::RejectedFamily;
    // The registered code (`schema/errors.yaml`) for the rejection, or
    // `nullptr` when admitted.
    const char* error_code = nullptr;
    // User-legible reason naming the family or the rejected construct.
    std::string reason;
    // SHA-256 of the verbatim template bytes as 64 lower-case hex digits.
    // Computed for every verdict, admission or rejection.
    std::string chat_template_digest;
};

// Runs the family gate, then the subset gate, over one model's declared
// template. `family` is the GGUF `general.architecture` value and
// `chat_template` the verbatim `tokenizer.chat_template` bytes; both are
// matched exactly, never normalized.
TemplateGateVerdict check_model_template(const TemplateSupportMatrix& matrix,
                                         std::string_view family,
                                         std::string_view chat_template);

}  // namespace okaki::core