// Handshake boundary policy tests (PR-016, PB-09): every rejection must name
// OKK-CPV-0001 and every accepted handshake must echo the protocol constants.
#include <string>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/handshake_policy.h"

using okaki::core::evaluate_handshake;
using okaki::core::kProtoMajor;
using okaki::core::kProtoMinor;
using okaki::core::kRequiredCapabilities;

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }
    // Nominal handshake: matching major/minor and the required bit.
    auto ok = evaluate_handshake(kProtoMajor, kProtoMinor, kRequiredCapabilities);
    assert(ok.accepted);
    assert(ok.rejection_reason.empty());

    // Additive older minor is accepted.
    assert(evaluate_handshake(kProtoMajor, 0, kRequiredCapabilities).accepted);

    // Unknown major fails closed.
    auto wrong_major = evaluate_handshake(2, 0, kRequiredCapabilities);
    assert(!wrong_major.accepted);
    assert(wrong_major.rejection_reason.find("OKK-CPV-0001") == 0);

    // A control plane requiring a newer minor than this engine build fails.
    auto too_new = evaluate_handshake(kProtoMajor, kProtoMinor + 1, kRequiredCapabilities);
    assert(!too_new.accepted);
    assert(too_new.rejection_reason.find("OKK-CPV-0001") == 0);

    // Missing required capability fails closed even with correct versions.
    auto missing_caps = evaluate_handshake(kProtoMajor, kProtoMinor, 0);
    assert(!missing_caps.accepted);
    assert(missing_caps.rejection_reason.find("OKK-CPV-0001") == 0);

    // Extra (unknown) capability bits from the client are ignored, not a
    // rejection: capability negotiation is a required-bit subset check.
    assert(evaluate_handshake(kProtoMajor, kProtoMinor,
                              kRequiredCapabilities | (1ULL << 40))
               .accepted);
    return 0;
}
