// Deterministic GGUF fuzz-lite corpus (PR-023b-2, SEC-006, design §3.2 module
// `loader`, §8 step 4).
//
// The reader and the tensor-table parser are driven over inputs nobody
// hand-built. Three classes, matching the wording the plan uses for this task:
//
//   truncated   every byte prefix of a well-formed base fixture
//   malformed   a seeded pseudorandom corruption of one of them
//   adversarial crafted shapes that sit exactly on a documented ceiling
//
// Everything is a pure function of the seed, so a failure reproduces from the
// command line alone, and the corpus size, runtime and allocation ceiling the
// harness reports are stable evidence rather than a flaky sample.
//
// This translation unit only generates bytes: it performs no parsing and makes
// no assertions, those live in gguf_fuzz_lite_test.cpp. The writers here are
// deliberately a second implementation that shares no code with the reader, so
// a defect in one cannot hide inside the other.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "okaki/gguf_reader.h"

namespace okaki::fuzz {

// The three corpus classes. `kCount` is the array bound, never a case class.
enum class CaseClass : std::uint8_t {
    kTruncated = 0,
    kMalformed,
    kAdversarial,
    kCount,
};

std::string_view class_name(CaseClass kind) noexcept;

// splitmix64: a small, well-understood generator with a 2^64 state, so the
// whole corpus is reproducible from one 64-bit seed and needs no dependency.
// It is not a cryptographic generator and must not be used as one.
class Random {
public:
    explicit Random(std::uint64_t seed) noexcept : state_(seed) {}

    // Next value in the sequence.
    std::uint64_t next() noexcept;

    // Uniform in [0, `bound`). A zero bound yields 0 instead of dividing by it:
    // building a corpus must never trap.
    std::uint64_t below(std::uint64_t bound) noexcept;

private:
    std::uint64_t state_ = 0;
};

struct FuzzCase {
    CaseClass kind = CaseClass::kAdversarial;
    // Names the operator that produced the input, for example "flip-byte".
    // Points into a string literal, so it stays valid for the process lifetime.
    std::string_view mutation = "unknown";
    std::vector<std::uint8_t> input;
    // The status this input must produce. Set for every crafted case so the
    // harness can hold the parser to a specific outcome rather than only to
    // "fails closed"; empty when the outcome is not part of the claim, as for
    // the pseudorandom corruptions.
    std::optional<loader::GgufStatus> expected;
};

struct Corpus {
    std::uint64_t seed = 0;
    std::array<std::size_t, static_cast<std::size_t>(CaseClass::kCount)> cases_per_class = {0,
                                                                                           0,
                                                                                           0};
    std::size_t input_bytes = 0;  // total corpus bytes, so size is evidence
    std::vector<FuzzCase> cases;
};

// Largest input the generator may produce. The harness derives its allocation
// ceiling from this bound, so a generator that quietly outgrows it would
// invalidate the evidence rather than fail loudly; the driver asserts it.
constexpr std::size_t kMaxGeneratedInputBytes = 64ull * 1024ull;

// Builds the corpus. Deterministic for `seed`.
//
// `mutations_per_class` scales the malformed class only. The truncated class is
// exhaustive over the base fixtures and therefore independent of both the seed
// and this count, so a smaller run still covers every truncation point.
Corpus build_corpus(std::uint64_t seed, std::uint64_t mutations_per_class);

}  // namespace okaki::fuzz