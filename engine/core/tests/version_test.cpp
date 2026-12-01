#ifndef NDEBUG
#undef NDEBUG  // test asserts must fire in Release (CI uses Release-only ports)
#endif
#include <cassert>
#include <string_view>

#include "okaki/version.h"

int main() {
    static_assert(okaki::core::kEngineName == "okaki-engine");
    assert(!okaki::core::kVersion.empty());
    return 0;
}
