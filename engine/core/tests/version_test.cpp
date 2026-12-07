#include <string_view>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/version.h"

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }
    static_assert(okaki::core::kEngineName == "okaki-engine");
    assert(!okaki::core::kVersion.empty());
    return 0;
}
