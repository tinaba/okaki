// Template support gate tests (PR-026c, TF-02 / RT-ADM-002): the matrix gate
// is exercised as pure logic on injected YAML text and template bytes, the
// same way compat_eval_test injects detections. The negative-registration case
// (an unsupported template construct refused at registration) is here too —
// this is the fail-closed path the runbook documents.
#include <cstdio>
#include <stdexcept>
#include <string>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/sha256.h"
#include "okaki/template_gate.h"

using okaki::core::TemplateGateOutcome;
using okaki::core::TemplateGateVerdict;
using okaki::core::TemplateSupportMatrix;
using okaki::core::check_model_template;
using okaki::core::parse_template_support_matrix;
using okaki::core::sha256_hex;

namespace {

// A minimal matrix mirroring schema/templates/support-matrix.yaml: one family
// with sampled evidence, one still awaiting corpus sampling.
constexpr const char* kMatrix = R"(
schema_version: 1
matrix_revision: 1
subset_version: "1.0.0"
fail_closed:
  lossy_approximation_allowed: false
  on_matrix_invalid: reject_registration
  on_family_unlisted: reject_registration
  on_family_not_supported: reject_registration
  on_unsupported_construct: reject_registration
  error_codes:
    family_unlisted: OKK-TPL-FAMILY-UNSUPPORTED
    family_not_supported: OKK-TPL-FAMILY-UNSUPPORTED
    unsupported_construct: OKK-TPL-UNSUPPORTED
    limit_exceeded: OKK-TPL-LIMIT
    malformed_template: OKK-TPL-MALFORMED
families:
  - id: llama
    status: supported
    note: "test row with recorded samples"
    sampled_templates:
      - source: "test fixture"
        template: "in-subset template bytes"
  - id: qwen2
    status: awaiting-corpus
    note: "test row without samples"
    sampled_templates: []
)";

// A template within the subset: one loop over the declared `messages`
// context variable with string-literal subscripts.
constexpr const char* kGoodTemplate =
    "{% for message in messages %}{{ message['role'] }}: {{ message['content'] }}\n"
    "{% endfor %}";

TemplateSupportMatrix load_matrix() {
    TemplateSupportMatrix matrix;
    std::string error;
    if (!parse_template_support_matrix(kMatrix, &matrix, &error)) {
        throw std::runtime_error("fixture matrix must parse: " + error);
    }
    return matrix;
}

void test_matrix_parse() {
    const TemplateSupportMatrix matrix = load_matrix();
    assert(matrix.families().size() == 2);
    assert(matrix.families()[0].id == "llama");
    assert(matrix.families()[0].status == "supported");
    assert(matrix.families()[1].id == "qwen2");
    assert(matrix.families()[1].status == "awaiting-corpus");
}

void test_matrix_parse_fails_closed() {
    TemplateSupportMatrix matrix;
    std::string error;
    auto fails = [&](const std::string& text, const char* fragment) {
        error.clear();
        assert(!parse_template_support_matrix(text, &matrix, &error));
        assert(error.find(fragment) != std::string::npos);
    };

    // Malformed YAML is a data failure, never an empty matrix that would
    // silently reject (or worse, admit) everything.
    fails("not: a-matrix: [", "malformed");
    // The matrix must describe the subset this engine implements.
    fails(R"(
schema_version: 1
matrix_revision: 1
subset_version: "2.0.0"
fail_closed:
  lossy_approximation_allowed: false
families:
  - id: llama
    status: supported
    sampled_templates:
      - source: "x"
)", "subset_version");
    // No families: the gate would reject by absence and hide the gap.
    fails(R"(
schema_version: 1
matrix_revision: 1
subset_version: "1.0.0"
fail_closed:
  lossy_approximation_allowed: false
families: []
)", "at least one family");
    // A matrix that allows lossy approximation is the TF-02 defect.
    fails(R"(
schema_version: 1
matrix_revision: 1
subset_version: "1.0.0"
fail_closed:
  lossy_approximation_allowed: true
families:
  - id: llama
    status: supported
    sampled_templates:
      - source: "x"
)", "lossy_approximation_allowed");
    // A `supported` row with no recorded samples is invented coverage.
    fails(R"(
schema_version: 1
matrix_revision: 1
subset_version: "1.0.0"
fail_closed:
  lossy_approximation_allowed: false
families:
  - id: llama
    status: supported
    note: "no samples"
    sampled_templates: []
)", "no sampled templates");
    // Unknown status values fail closed rather than defaulting to admit.
    fails(R"(
schema_version: 1
matrix_revision: 1
subset_version: "1.0.0"
fail_closed:
  lossy_approximation_allowed: false
families:
  - id: llama
    status: certified
    sampled_templates:
      - source: "x"
)", "unknown status");
    // Duplicate family ids are ambiguous data.
    fails(R"(
schema_version: 1
matrix_revision: 1
subset_version: "1.0.0"
fail_closed:
  lossy_approximation_allowed: false
families:
  - id: llama
    status: awaiting-corpus
    sampled_templates: []
  - id: llama
    status: awaiting-corpus
    sampled_templates: []
)", "twice");
    assert(error.find("twice") != std::string::npos);
}

void test_family_gate_rejects_unlisted_and_awaiting() {
    const TemplateSupportMatrix matrix = load_matrix();
    // A family absent from the matrix is rejected fail-closed with the
    // registered code, and the reason names the family (user-legible).
    const TemplateGateVerdict unlisted =
        check_model_template(matrix, "gpt2", kGoodTemplate);
    assert(unlisted.outcome == TemplateGateOutcome::RejectedFamily);
    assert(unlisted.error_code != nullptr);
    assert(std::string(unlisted.error_code) == "OKK-TPL-FAMILY-UNSUPPORTED");
    assert(unlisted.reason.find("gpt2") != std::string::npos);
    // An empty architecture string is not a family the matrix knows either.
    assert(check_model_template(matrix, "", kGoodTemplate).outcome ==
           TemplateGateOutcome::RejectedFamily);
    // A listed but not-yet-sampled family is rejected the same way.
    const TemplateGateVerdict awaiting =
        check_model_template(matrix, "qwen2", kGoodTemplate);
    assert(awaiting.outcome == TemplateGateOutcome::RejectedFamily);
    assert(std::string(awaiting.error_code) == "OKK-TPL-FAMILY-UNSUPPORTED");
    assert(awaiting.reason.find("awaiting-corpus") != std::string::npos);
}

void test_unsupported_construct_rejected_at_registration() {
    // The negative registration case: a template with `{% macro %}` — outside
    // the subset — is refused for an admitted family, with the parser's
    // registered code and a user-legible reason.
    const TemplateSupportMatrix matrix = load_matrix();
    const TemplateGateVerdict verdict = check_model_template(
        matrix, "llama", "{% macro header() %}x{% endmacro %}{{ messages[0]['content'] }}");
    assert(verdict.outcome == TemplateGateOutcome::RejectedTemplate);
    assert(verdict.error_code != nullptr);
    assert(std::string(verdict.error_code) == "OKK-TPL-UNSUPPORTED");
    assert(!verdict.reason.empty());
    // A ceiling breach and a malformed template carry their own codes.
    std::string deep(static_cast<std::string::size_type>(17) * 16, ' ');
    for (int i = 0; i < 17; ++i) {
        deep += "{% if true %}";
    }
    deep += "x";
    for (int i = 0; i < 17; ++i) {
        deep += "{% endif %}";
    }
    const TemplateGateVerdict limited = check_model_template(matrix, "llama", deep);
    assert(limited.outcome == TemplateGateOutcome::RejectedTemplate);
    assert(std::string(limited.error_code) == "OKK-TPL-LIMIT");
    const TemplateGateVerdict malformed =
        check_model_template(matrix, "llama", "{{ }}");
    assert(malformed.outcome == TemplateGateOutcome::RejectedTemplate);
    assert(std::string(malformed.error_code) == "OKK-TPL-MALFORMED");
}

void test_admission_and_digest() {
    const TemplateSupportMatrix matrix = load_matrix();
    const TemplateGateVerdict admitted =
        check_model_template(matrix, "llama", kGoodTemplate);
    assert(admitted.outcome == TemplateGateOutcome::Admitted);
    assert(admitted.error_code == nullptr);
    // The digest is SHA-256 over exactly the declared bytes, in the wire form.
    assert(admitted.chat_template_digest == sha256_hex(kGoodTemplate));
    assert(admitted.chat_template_digest.size() == 64);
    // Stability: the same bytes always produce the same digest, and the
    // digest is over the bytes as declared — trailing whitespace changes it.
    const TemplateGateVerdict again =
        check_model_template(matrix, "llama", kGoodTemplate);
    assert(again.chat_template_digest == admitted.chat_template_digest);
    assert(check_model_template(matrix, "llama", std::string(kGoodTemplate) + "\n")
               .chat_template_digest != admitted.chat_template_digest);
    // Rejections still carry the digest so the audit log can pair code with it.
    const TemplateGateVerdict rejected = check_model_template(
        matrix, "llama", "{% macro header() %}x{% endmacro %}");
    assert(rejected.chat_template_digest ==
           sha256_hex("{% macro header() %}x{% endmacro %}"));
    const TemplateGateVerdict family_rejected =
        check_model_template(matrix, "gpt2", kGoodTemplate);
    assert(family_rejected.chat_template_digest == sha256_hex(kGoodTemplate));
}

int run() {
    test_matrix_parse();
    test_matrix_parse_fails_closed();
    test_family_gate_rejects_unlisted_and_awaiting();
    test_unsupported_construct_rejected_at_registration();
    test_admission_and_digest();
    std::printf("template_gate_test: all tests passed\n");
    return 0;
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }
    // Test main never lets exceptions escape (bugprone-exception-escape); a
    // broken fixture is a hard failure with the message surfaced.
    try {
        return run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "template_gate_test: unexpected exception: %s\n", e.what());
        return 1;
    }
}