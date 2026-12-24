#include "okaki/bpe_encode.h"

#include <utility>

namespace okaki::loader {
namespace {

bool is_ascii_whitespace(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

}  // namespace

EncodeStatus BpeEncoder::init(std::span<const GgufValue> tokens) noexcept {
    tokens_.clear();
    index_.clear();
    initialised_ = false;
    tokens_.reserve(tokens.size());
    for (std::size_t id = 0; id < tokens.size(); ++id) {
        if (tokens[id].type != GgufValueType::kString) {
            return EncodeStatus::kNonStringToken;
        }
        if (!index_.emplace(tokens[id].text, static_cast<std::uint32_t>(id)).second) {
            return EncodeStatus::kDuplicateVocabularyEntry;
        }
        tokens_.push_back(tokens[id].text);
    }
    initialised_ = true;
    return EncodeStatus::kOk;
}

EncodeStatus BpeEncoder::encode(std::string_view text, const BpeMergeTable& merges,
                                std::vector<std::uint32_t>& out) const noexcept {
    out.clear();
    if (!initialised_) {
        return EncodeStatus::kNotInitialised;
    }
    std::size_t begin = 0;
    while (begin < text.size()) {
        const bool whitespace = is_ascii_whitespace(text[begin]);
        std::size_t end = begin + 1;
        while (end < text.size() && is_ascii_whitespace(text[end]) == whitespace) {
            ++end;
        }
        std::vector<std::string_view> partition;
        merges.apply(text.substr(begin, end - begin), partition);
        for (const std::string_view residual : partition) {
            const auto it = index_.find(residual);
            if (it == index_.end()) {
                out.clear();
                return EncodeStatus::kResidualUnresolvable;
            }
            out.push_back(it->second);
        }
        begin = end;
    }
    return EncodeStatus::kOk;
}

EncodeStatus BpeEncoder::decode(std::span<const std::uint32_t> ids, std::string& out) const noexcept {
    out.clear();
    if (!initialised_) {
        return EncodeStatus::kNotInitialised;
    }
    for (const std::uint32_t id : ids) {
        if (id >= tokens_.size()) {
            out.clear();
            return EncodeStatus::kTokenOutOfRange;
        }
        out.append(tokens_[id]);
    }
    return EncodeStatus::kOk;
}

const char* encode_status_name(EncodeStatus status) noexcept {
    switch (status) {
        case EncodeStatus::kOk:
            return "ok";
        case EncodeStatus::kNotInitialised:
            return "encoder not initialised";
        case EncodeStatus::kNonStringToken:
            return "non-string token";
        case EncodeStatus::kDuplicateVocabularyEntry:
            return "duplicate vocabulary entry";
        case EncodeStatus::kResidualUnresolvable:
            return "residual piece has no vocabulary entry";
        case EncodeStatus::kTokenOutOfRange:
            return "token id out of range";
    }
    return nullptr;
}

const char* encode_status_error_code(EncodeStatus status) noexcept {
    switch (status) {
        case EncodeStatus::kOk:
            return nullptr;
        case EncodeStatus::kNotInitialised:
        case EncodeStatus::kNonStringToken:
        case EncodeStatus::kDuplicateVocabularyEntry:
        case EncodeStatus::kResidualUnresolvable:
        case EncodeStatus::kTokenOutOfRange:
            return "OKK-TKN-MALFORMED";
    }
    return nullptr;
}

}  // namespace okaki::loader
