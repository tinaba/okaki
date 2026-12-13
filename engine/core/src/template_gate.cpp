#include "okaki/template_gate.h"

#include <algorithm>
#include <string>

#include <yaml-cpp/yaml.h>

#include "okaki/chat_template.h"
#include "okaki/sha256.h"

namespace okaki::core {
namespace {

constexpr std::string_view kStatusSupported = "supported";
constexpr std::string_view kStatusAwaitingCorpus = "awaiting-corpus";

// The registered family-gate code. The matrix's own `fail_closed.error_codes`
// must name this same code (scripts/validate_matrix.py enforces the literal);
// the engine reads codes from the registry, never from data, so a matrix edit
// cannot redirect a rejection to a differently-meaning code.
constexpr const char* kFamilyUnsupportedCode = "OKK-TPL-FAMILY-UNSUPPORTED";

TemplateGateVerdict reject(TemplateGateOutcome outcome, const char* code,
                           std::string reason, std::string digest) {
    TemplateGateVerdict verdict;
    verdict.outcome = outcome;
    verdict.error_code = code;
    verdict.reason = std::move(reason);
    verdict.chat_template_digest = std::move(digest);
    return verdict;
}

}  // namespace

bool parse_template_support_matrix(std::string_view yaml_text,
                                   TemplateSupportMatrix* out, std::string* error) {
    try {
        // yaml-cpp has no string_view overload; one copy is cheaper than the
        // alternative of widening every caller.
        const YAML::Node doc = YAML::Load(std::string(yaml_text));
        if (!doc.IsMap()) {
            *error = "template support matrix must be a mapping";
            return false;
        }
        const std::string subset_version =
            doc["subset_version"].as<std::string>("");
        if (subset_version != kTemplateGateSubsetVersion) {
            *error = "template support matrix declares subset_version '" + subset_version +
                     "' but this engine implements '" + std::string(kTemplateGateSubsetVersion) +
                     "'";
            return false;
        }
        const YAML::Node policy = doc["fail_closed"];
        if (!policy.IsMap() || policy["lossy_approximation_allowed"].as<bool>(true)) {
            *error = "template support matrix fail_closed must state "
                     "lossy_approximation_allowed: false (TF-02)";
            return false;
        }
        const YAML::Node families = doc["families"];
        if (!families.IsSequence() || families.size() == 0) {
            *error = "template support matrix must list at least one family";
            return false;
        }
        TemplateSupportMatrix matrix;
        std::vector<std::string> seen;
        for (const YAML::Node& node : families) {
            TemplateFamilyRow row;
            row.id = node["id"].as<std::string>("");
            row.status = node["status"].as<std::string>("");
            if (row.id.empty()) {
                *error = "template support matrix family row is missing 'id'";
                return false;
            }
            if (row.status != kStatusSupported && row.status != kStatusAwaitingCorpus) {
                *error = "template support matrix family '" + row.id +
                         "' has unknown status '" + row.status + "'";
                return false;
            }
            if (std::find(seen.begin(), seen.end(), row.id) != seen.end()) {
                *error = "template support matrix lists family '" + row.id + "' twice";
                return false;
            }
            // A `supported` row with no recorded samples is invented coverage;
            // the same rule scripts/validate_matrix.py enforces at review time.
            const YAML::Node samples = node["sampled_templates"];
            if (row.status == kStatusSupported &&
                (!samples.IsSequence() || samples.size() == 0)) {
                *error = "template support matrix family '" + row.id +
                         "' is 'supported' but records no sampled templates";
                return false;
            }
            seen.push_back(row.id);
            matrix.add_family(std::move(row));
        }
        *out = std::move(matrix);
        return true;
    } catch (const YAML::Exception& exception) {
        *error = std::string("template support matrix YAML is malformed: ") + exception.what();
        return false;
    }
}

TemplateGateVerdict check_model_template(const TemplateSupportMatrix& matrix,
                                         std::string_view family,
                                         std::string_view chat_template) {
    // The digest covers exactly the bytes the model declared, for every
    // outcome: the audit log pairs the rejection code with this digest.
    const std::string digest = sha256_hex(chat_template);

    const TemplateFamilyRow* row = nullptr;
    for (const TemplateFamilyRow& candidate : matrix.families()) {
        if (candidate.id == family) {
            row = &candidate;
            break;
        }
    }
    if (row == nullptr) {
        return reject(TemplateGateOutcome::RejectedFamily, kFamilyUnsupportedCode,
                      "chat template family '" + std::string(family) +
                          "' is not listed in the template support matrix; okaki has no "
                          "sampled evidence that this family's templates stay within the "
                          "documented subset",
                      std::move(digest));
    }
    if (row->status != kStatusSupported) {
        return reject(TemplateGateOutcome::RejectedFamily, kFamilyUnsupportedCode,
                      "chat template family '" + row->id + "' is listed as '" + row->status +
                          "'; template sampling has not produced evidence to admit it",
                      std::move(digest));
    }

    okaki::loader::TemplateAst parsed;
    const okaki::loader::TemplateStatus status = okaki::loader::parse_chat_template(
        chat_template, okaki::loader::TemplateLimits{}, parsed);
    if (status != okaki::loader::TemplateStatus::kOk) {
        return reject(TemplateGateOutcome::RejectedTemplate,
                      okaki::loader::template_status_error_code(status),
                      std::string("chat template rejected: ") +
                          okaki::loader::template_status_name(status),
                      std::move(digest));
    }

    TemplateGateVerdict verdict;
    verdict.outcome = TemplateGateOutcome::Admitted;
    verdict.error_code = nullptr;
    verdict.reason = "chat template family '" + row->id +
                     "' is supported and the template parses within subset " +
                     std::string(kTemplateGateSubsetVersion);
    verdict.chat_template_digest = std::move(digest);
    return verdict;
}

}  // namespace okaki::core