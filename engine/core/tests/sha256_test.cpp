// SHA-256 known-answer tests (OD-9 / PR-026a). The vectors are the published
// FIPS 180-4 examples, so the provider is checked against the specification
// rather than against another implementation.
#include <string>
#include <string_view>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/sha256.h"

namespace {

// Published vectors: the FIPS 180-4 Appendix B examples plus the NIST
// one-million-'a' message.
struct KnownAnswer {
    std::string_view message;
    const char *hex;
};

constexpr std::string_view kEmpty;
constexpr std::string_view kAbc = "abc";
constexpr std::string_view kFips56 =
    "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";

constexpr KnownAnswer kVectors[] = {
    {kEmpty, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
    {"a", "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb"},
    {kAbc, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
    {kFips56, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
};

constexpr const char *kMillionAHex =
    "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0";

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    for (const KnownAnswer &vector : kVectors) {
        const okaki::core::Sha256Digest expected_oneshot = okaki::core::sha256(vector.message);
        assert(okaki::core::sha256_hex(vector.message) == vector.hex);

        // Streaming the same bytes one at a time must reproduce the one-shot
        // digest. This drives the padding path through every partial-buffer
        // position, including the 56-byte message whose pad still leaves room
        // for its length block in the same block.
        okaki::core::Sha256Context byte_at_a_time;
        for (const char byte : vector.message) {
            byte_at_a_time.update(std::string_view(&byte, 1));
        }
        assert(byte_at_a_time.finalize() == expected_oneshot);
    }

    // The 1,000,000-'a' NIST message, fed in chunk sizes that straddle the
    // 64-byte block boundary in both directions.
    const std::string million_a(1000000, 'a');
    const std::string_view million_view = million_a;
    assert(okaki::core::sha256_hex(million_view) == kMillionAHex);
    for (const std::size_t chunk : {std::size_t(1), std::size_t(3), std::size_t(7),
                                    std::size_t(63), std::size_t(64), std::size_t(65),
                                    std::size_t(4096)}) {
        okaki::core::Sha256Context context;
        for (std::size_t offset = 0; offset < million_view.size(); offset += chunk) {
            context.update(million_view.substr(offset, chunk));
        }
        const okaki::core::Sha256Digest chunked = context.finalize();
        assert(chunked == okaki::core::sha256(million_view));
    }

    // Two independent contexts over the same bytes agree, so the digest is a
    // function of the input and not of prior use.
    assert(okaki::core::sha256("chat-template") == okaki::core::sha256("chat-template"));

    // Distinct templates must not collide, which is what makes the digest
    // usable as a template identity.
    assert(okaki::core::sha256("{{user}}") != okaki::core::sha256("{{user}} "));
    assert(okaki::core::sha256("a") != okaki::core::sha256("aa"));

    // The hex form is 64 lower-case digits spelling out the raw bytes.
    {
        const okaki::core::Sha256Digest digest = okaki::core::sha256("abc");
        const std::string hex = okaki::core::sha256_hex("abc");
        assert(hex.size() == okaki::core::kSha256DigestSize * 2);
        for (std::size_t i = 0; i < digest.size(); ++i) {
            const std::uint8_t byte = digest[i];
            const std::uint8_t high = static_cast<std::uint8_t>(byte >> 4);
            const std::uint8_t low = static_cast<std::uint8_t>(byte & 0x0f);
            assert(hex[i * 2] == (high > 9 ? 'a' + high - 10 : '0' + high));
            assert(hex[i * 2 + 1] == (low > 9 ? 'a' + low - 10 : '0' + low));
        }
    }

    return 0;
}