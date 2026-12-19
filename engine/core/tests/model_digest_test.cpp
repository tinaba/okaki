// OD-12 locator verification tests (issue #190): the digest check the engine
// runs before mapping a model file. Published FIPS 180-4 vectors pin the
// digest provider; the file-level cases pin the fail-closed behaviour on a
// mismatch, an unreadable file, and a non-canonical expected digest.
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/model_digest.h"
#include "okaki/sha256.h"

namespace {

void write_file(const std::filesystem::path& path, const std::vector<unsigned char>& bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    using okaki::core::is_canonical_sha256_hex;
    using okaki::core::ModelDigestStatus;
    using okaki::core::verify_model_file_digest;

    // Canonical-form gate.
    assert(is_canonical_sha256_hex(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    assert(!is_canonical_sha256_hex(""));
    assert(!is_canonical_sha256_hex("abc"));
    assert(!is_canonical_sha256_hex(
        "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"));
    assert(!is_canonical_sha256_hex(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015a"));
    assert(!is_canonical_sha256_hex(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015adz"));

    const std::filesystem::path dir = std::filesystem::temp_directory_path();
    const std::filesystem::path model = dir / "okaki_model_digest_test.gguf";
    const std::filesystem::path missing = dir / "okaki_model_digest_missing_test.gguf";
    const std::filesystem::path empty = dir / "okaki_model_digest_empty_test.gguf";

    // Known content: the FIPS 180-4 "abc" vector.
    const std::vector<unsigned char> abc{'a', 'b', 'c'};
    write_file(model, abc);
    const std::string abc_hex = okaki::core::sha256_hex("abc");
    assert(abc_hex ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(verify_model_file_digest(model, abc_hex) == ModelDigestStatus::kOk);

    // One byte off fails closed as a mismatch.
    std::string wrong = abc_hex;
    wrong[63] = (wrong[63] == 'a') ? 'b' : 'a';
    assert(verify_model_file_digest(model, wrong) == ModelDigestStatus::kDigestMismatch);

    // A non-canonical expected digest can never match: fail closed.
    std::string upper = abc_hex;
    for (char& c : upper) {
        if (c >= 'a' && c <= 'f') {
            c = static_cast<char>(c - ('a' - 'A'));
        }
    }
    assert(verify_model_file_digest(model, upper) == ModelDigestStatus::kDigestMismatch);

    // A missing file is unreadable, not a mismatch: the two codes separate
    // "wrong file" from "no file" for the operator.
    assert(verify_model_file_digest(missing, abc_hex) == ModelDigestStatus::kFileUnreadable);
    { std::ofstream file(empty, std::ios::binary | std::ios::trunc); }
    assert(verify_model_file_digest(empty, abc_hex) == ModelDigestStatus::kFileUnreadable);

    // Multi-chunk content straddling the 1 MiB streaming chunk boundary:
    // the streamed digest must equal the one-shot digest of the same bytes.
    std::vector<unsigned char> large(3 * (1u << 20) + 777);
    for (std::size_t i = 0; i < large.size(); ++i) {
        large[i] = static_cast<unsigned char>(i * 31u + 7u);
    }
    write_file(model, large);
    std::string pattern;
    pattern.reserve(large.size());
    for (const unsigned char byte : large) {
        pattern.push_back(static_cast<char>(byte));
    }
    assert(verify_model_file_digest(model, okaki::core::sha256_hex(pattern)) ==
           ModelDigestStatus::kOk);

    std::filesystem::remove(model);
    std::filesystem::remove(empty);
    return 0;
}