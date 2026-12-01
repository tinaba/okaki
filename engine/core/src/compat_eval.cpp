#include "okaki/compat_eval.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <string_view>

#include <yaml-cpp/yaml.h>

namespace okaki::core {
namespace {

bool is_pending_or_empty(const std::string& value) {
    if (value.empty()) {
        return true;
    }
    return value.rfind("pending", 0) == 0;
}

// Parses "570.74.14" style dotted versions into numeric parts. Returns
// false for anything non-numeric so callers fail closed.
bool parse_version(const std::string& text, std::vector<std::uint64_t>* parts) {
    parts->clear();
    std::stringstream stream(text);
    std::string field;
    while (std::getline(stream, field, '.')) {
        if (field.empty() ||
            !std::all_of(field.begin(), field.end(),
                         [](unsigned char c) { return std::isdigit(c) != 0; })) {
            return false;
        }
        parts->push_back(std::stoull(field));
    }
    return !parts->empty();
}

// -1 if a < b, 0 if equal, 1 if greater. Shorter dotted versions are padded
// with zero components ("570.74" == "570.74.0").
int compare_version(const std::vector<std::uint64_t>& a,
                    const std::vector<std::uint64_t>& b) {
    const size_t width = std::max(a.size(), b.size());
    for (size_t i = 0; i < width; ++i) {
        const std::uint64_t left = i < a.size() ? a[i] : 0;
        const std::uint64_t right = i < b.size() ? b[i] : 0;
        if (left < right) {
            return -1;
        }
        if (left > right) {
            return 1;
        }
    }
    return 0;
}

std::string fail(const std::string& field, const std::string& detected,
                 const std::string& expected) {
    return "compat fail closed: " + field + " detected '" + detected +
           "' does not satisfy expected '" + expected + "'";
}

CompatDecision fail_closed(const std::string& text) {
    CompatDecision decision;
    decision.outcome = CompatOutcome::FailClosed;
    decision.text = text;
    return decision;
}

bool check_version_range(const std::string& label, const std::string& detected,
                         const std::string& min_expected,
                         const std::string& max_expected,
                         CompatDecision* failure) {
    std::vector<std::uint64_t> det, lo, hi;
    if (!parse_version(detected, &det)) {
        *failure = fail_closed(fail(label + " version", detected,
                                    "parseable [" + min_expected + ", " +
                                        max_expected + "]"));
        return false;
    }
    if (!parse_version(min_expected, &lo) || !parse_version(max_expected, &hi)) {
        *failure = fail_closed(fail(label + " version", detected,
                                    "parseable [" + min_expected + ", " +
                                        max_expected + "]"));
        return false;
    }
    if (compare_version(det, lo) < 0 || compare_version(det, hi) > 0) {
        *failure = fail_closed(fail(label + " version", detected,
                                    "in [" + min_expected + ", " + max_expected + "]"));
        return false;
    }
    return true;
}

bool check_exact_version(const std::string& label, const std::string& detected,
                         const std::string& expected, CompatDecision* failure) {
    std::vector<std::uint64_t> det, exp;
    if (!parse_version(detected, &det) || !parse_version(expected, &exp) ||
        compare_version(det, exp) != 0) {
        *failure = fail_closed(fail(label + " version", detected, expected));
        return false;
    }
    return true;
}

}  // namespace

bool parse_compat_matrix(const std::string& yaml_text, CompatMatrix* out,
                         std::string* error) {
    try {
        const YAML::Node doc = YAML::Load(yaml_text);
        if (!doc.IsMap() || !doc["entries"].IsSequence()) {
            *error = "compat matrix must be a mapping with an 'entries' sequence";
            return false;
        }
        CompatMatrix matrix;
        for (const YAML::Node& node : doc["entries"]) {
            CompatEntry entry;
            entry.id = node["id"].as<std::string>("");
            entry.status = node["status"].as<std::string>("");
            entry.gpu_model = node["gpu_model"].as<std::string>("");
            entry.compute_capability = node["compute_capability"].as<std::string>("");
            entry.operating_system = node["operating_system"].as<std::string>("");
            entry.gpu_memory_gb = node["gpu_memory_gb"].as<double>(0.0);
            entry.driver_min = node["driver_min"].as<std::string>("");
            entry.driver_max = node["driver_max"].as<std::string>("");
            entry.cuda_runtime = node["cuda_runtime"].as<std::string>("");
            entry.cublaslt = node["cublaslt"].as<std::string>("");
            entry.nvml = node["nvml"].as<std::string>("");
            entry.engine_version_min = node["engine_version_min"].as<std::string>("");
            entry.engine_version_max = node["engine_version_max"].as<std::string>("");
            if (entry.id.empty() || entry.gpu_model.empty()) {
                *error = "compat matrix entry is missing 'id' or 'gpu_model'";
                return false;
            }
            matrix.add_entry(std::move(entry));
        }
        if (matrix.entries().empty()) {
            *error = "compat matrix has no entries";
            return false;
        }
        *out = std::move(matrix);
        return true;
    } catch (const YAML::Exception& exception) {
        *error = std::string("compat matrix YAML is malformed: ") + exception.what();
        return false;
    }
}

CompatDecision evaluate_compat(const CompatMatrix& matrix,
                               const DetectedRuntime& detected) {
    if (matrix.entries().empty()) {
        return fail_closed("compat fail closed: matrix contains no entries");
    }

    const CompatEntry* matched = nullptr;
    for (const CompatEntry& entry : matrix.entries()) {
        if (entry.gpu_model == detected.gpu_model &&
            entry.operating_system == detected.operating_system) {
            matched = &entry;
            break;
        }
    }
    if (matched == nullptr) {
        return fail_closed(
            fail("gpu_model+operating_system",
                 detected.gpu_model + " / " + detected.operating_system,
                 "a matrix entry for this combination"));
    }

    // Non-certified or pending expected values keep the entry unusable at
    // runtime (RT-COMP-002); this is what holds uncertified combinations
    // closed until REL evidence lands (A-3).
    const std::pair<std::string_view, std::string> expected_fields[] = {
        {"status", matched->status},
        {"driver_min", matched->driver_min},
        {"driver_max", matched->driver_max},
        {"cuda_runtime", matched->cuda_runtime},
        {"cublaslt", matched->cublaslt},
        {"nvml", matched->nvml},
        {"engine_version_min", matched->engine_version_min},
        {"engine_version_max", matched->engine_version_max},
        {"compute_capability", matched->compute_capability},
    };
    for (const auto& field : expected_fields) {
        if (field.first == std::string_view("status")) {
            if (field.second != "certified") {
                return fail_closed("compat fail closed: matrix entry '" +
                                   matched->id + "' status is '" + field.second +
                                   "' (only 'certified' admits runtime work)");
            }
            continue;
        }
        if (is_pending_or_empty(field.second)) {
            return fail_closed("compat fail closed: matrix entry '" + matched->id +
                               "' field " + std::string(field.first) +
                               " is not certified ('" + field.second + "')");
        }
    }

    CompatDecision failure;
    if (!check_version_range("driver", detected.driver_version,
                             matched->driver_min, matched->driver_max, &failure)) {
        return failure;
    }
    if (!check_exact_version("cuda runtime", detected.cuda_runtime_version,
                             matched->cuda_runtime, &failure)) {
        return failure;
    }
    if (!check_exact_version("cublaslt", detected.cublaslt_version, matched->cublaslt,
                             &failure)) {
        return failure;
    }
    if (!check_exact_version("nvml", detected.nvml_version, matched->nvml, &failure)) {
        return failure;
    }
    if (!check_version_range("engine", detected.engine_version,
                             matched->engine_version_min,
                             matched->engine_version_max, &failure)) {
        return failure;
    }
    if (detected.compute_capability != matched->compute_capability) {
        return fail_closed(fail("compute_capability", detected.compute_capability,
                                matched->compute_capability));
    }
    constexpr std::uint64_t kGi = 1024ULL * 1024ULL * 1024ULL;
    if (detected.gpu_memory_bytes <
        static_cast<std::uint64_t>(matched->gpu_memory_gb) * kGi) {
        return fail_closed(fail("gpu_memory", std::to_string(detected.gpu_memory_bytes),
                                ">=" + std::to_string(matched->gpu_memory_gb) + " GiB"));
    }

    CompatDecision decision;
    decision.outcome = CompatOutcome::Certified;
    decision.entry_id = matched->id;
    decision.text = "certified against matrix entry '" + matched->id +
                    "': driver=" + detected.driver_version +
                    " gpu=" + detected.gpu_model + " compute=" +
                    detected.compute_capability +
                    " cuda=" + detected.cuda_runtime_version +
                    " nvml=" + detected.nvml_version;
    return decision;
}

}  // namespace okaki::core
