// OD-12 model locator verification (design §16 OD-12, issue #190).
//
// The control plane resolves the admitted model's registry ID to a file and
// passes the absolute path plus the file SHA-256 digest on LoadRequest. The
// engine verifies the digest before mapping any weights (§8 VERIFY precedent)
// and fails closed on a mismatch, an unreadable file, or a malformed locator
// (OKK-MDL-LOCATOR-ABSENT / OKK-MDL-DIGEST-MISMATCH). The digest is streamed
// through the same first-party SHA-256 provider the §8 VERIFY digests use
// (OD-9), so a multi-gigabyte model file is never buffered in memory.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace okaki::core {

// True when `digest` is exactly 64 lower-case hexadecimal digits — the
// canonical wire form of a SHA-256 hex digest.
bool is_canonical_sha256_hex(std::string_view digest) noexcept;

enum class ModelDigestStatus : std::uint8_t {
  kOk = 0,
  /// The locator file could not be opened or read (missing, permissions, ...).
  kFileUnreadable,
  /// The file's SHA-256 differs from the locator digest. A non-canonical
  /// `expected_hex` also reports this status: the load fails closed either
  /// way and the locator-shape check is enforced at the service boundary.
  kDigestMismatch,
};

const char* model_digest_status_name(ModelDigestStatus status) noexcept;

// Streams the file at `path` through SHA-256 and compares the result with
// `expected_hex`. Never throws.
ModelDigestStatus verify_model_file_digest(const std::filesystem::path& path,
                                           std::string_view expected_hex) noexcept;

}  // namespace okaki::core