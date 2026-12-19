#include "okaki/model_digest.h"

#include <span>

#include "okaki/mapped_file.h"
#include "okaki/sha256.h"

namespace okaki::core {
namespace {

// Chunk size for streaming the mapped image through SHA-256: large enough to
// amortize the span bookkeeping, small enough that the chunk never overflows
// a 32-bit size field on 32-bit hosts.
constexpr std::size_t kHashChunkBytes = 1u << 20;

}  // namespace

bool is_canonical_sha256_hex(std::string_view digest) noexcept {
    if (digest.size() != 2 * kSha256DigestSize) {
        return false;
    }
    for (const char c : digest) {
        const bool digit = c >= '0' && c <= '9';
        const bool lower_hex = c >= 'a' && c <= 'f';
        if (!digit && !lower_hex) {
            return false;
        }
    }
    return true;
}

const char* model_digest_status_name(ModelDigestStatus status) noexcept {
    switch (status) {
        case ModelDigestStatus::kOk:
            return "ok";
        case ModelDigestStatus::kFileUnreadable:
            return "file-unreadable";
        case ModelDigestStatus::kDigestMismatch:
            return "digest-mismatch";
    }
    return "unknown";
}

ModelDigestStatus verify_model_file_digest(const std::filesystem::path& path,
                                           std::string_view expected_hex) noexcept {
    if (!is_canonical_sha256_hex(expected_hex)) {
        // A locator digest that is not canonical can never be trusted; the
        // load fails closed the same way as a byte-level mismatch.
        return ModelDigestStatus::kDigestMismatch;
    }
    io::MappedFile file;
    // An empty or missing file reports kStatFailed/kOpenFailed: both mean the
    // locator file is not usable, which the service maps to a fail-closed
    // rejection (OKK-MDL-LOCATOR-ABSENT).
    const io::MappedFileStatus opened = io::MappedFile::open(path, file);
    if (opened != io::MappedFileStatus::kOk) {
        return ModelDigestStatus::kFileUnreadable;
    }

    Sha256Context context;
    const std::span<const std::uint8_t> bytes = file.bytes();
    for (std::size_t offset = 0; offset < bytes.size(); offset += kHashChunkBytes) {
        const std::size_t chunk =
            (bytes.size() - offset < kHashChunkBytes) ? bytes.size() - offset : kHashChunkBytes;
        context.update(std::string_view(reinterpret_cast<const char*>(bytes.data() + offset), chunk));
    }
    const Sha256Digest digest = context.finalize();

    // Constant-time-ish compare: the digest of an untrusted file must not be
    // leaked byte-by-byte through an early-exit comparison.
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < kSha256DigestSize; ++i) {
        static constexpr char kHexDigits[] = "0123456789abcdef";
        const char actual[2] = {kHexDigits[digest[i] >> 4], kHexDigits[digest[i] & 0x0F]};
        difference |= static_cast<std::uint8_t>(actual[0] ^ expected_hex[2 * i]);
        difference |= static_cast<std::uint8_t>(actual[1] ^ expected_hex[2 * i + 1]);
    }
    return difference == 0 ? ModelDigestStatus::kOk : ModelDigestStatus::kDigestMismatch;
}

}  // namespace okaki::core