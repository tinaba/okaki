// SHA-256 (FIPS 180-4) for the runtime core.
//
// OD-9 (`docs/design.md` §16) assigns `chat_template_digest` to the engine and
// requirements §13.1 pins the algorithm, but the design's library table lists
// crypto only on the control-plane row. The provider is therefore first-party
// rather than a vcpkg dependency: `engine/vcpkg.json` and the engine's Runtime
// Library Records stay unchanged. SHA-256 is a fixed published algorithm, so
// the implementation is checked against published known-answer vectors in
// `tests/sha256_test.cpp` instead of resting on vendor trust.
//
// The context is streaming rather than one-shot because the same provider is
// the precedent for the §8 step 4 VERIFY file digests (RT-MOD-005), which run
// over whole model files and must not be buffered in memory.
//
// Vendor-neutral and header-only in its dependencies: every shift and mask is
// on `std::uint32_t`, so the byte order is spelled out and the result does not
// depend on the host's endianness.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace okaki::core {

constexpr std::size_t kSha256DigestSize = 32;

using Sha256Digest = std::array<std::uint8_t, kSha256DigestSize>;

// Incremental SHA-256 over a byte stream. Default-constructed to the standard
// initial state. `update` may be called any number of times, including zero;
// `finalize` applies the pad and length block and must be called exactly once —
// a second call would hash the first call's padding.
class Sha256Context {
  public:
    Sha256Context() noexcept;

    void update(std::string_view data) noexcept;

    /// Applies padding and returns the digest in network byte order.
    Sha256Digest finalize() noexcept;

  private:
    void transform(const std::uint8_t *block) noexcept;

    std::uint32_t state_[8];
    std::uint8_t buffer_[64];
    std::uint64_t length_;   // bytes fed so far, for the trailing length block
    std::size_t buffered_;   // bytes currently held in buffer_
};

/// One-shot digest of a contiguous byte range.
Sha256Digest sha256(std::string_view data) noexcept;

/// The digest as 64 lower-case hexadecimal digits, the wire form used for a
/// digest in the model manifest. Allocates; may throw `std::bad_alloc`.
std::string sha256_hex(std::string_view data);

}  // namespace okaki::core