// Test-support header: the single place where engine test translation units
// decide whether `assert` is live, plus a run-time proof that it is.
//
// The Windows CI job configures with the Visual Studio generator and builds
// `--config Release`, whose release flags add `/DNDEBUG`. With that macro
// defined every `assert` compiles to a no-op, so a test would report success
// while checking nothing. `NDEBUG` must therefore be removed *before*
// `<cassert>` is included, and unconditionally: an `#ifndef NDEBUG` guard
// around the `#undef` cannot work, because when the macro arrives on the
// command line the guard excludes the `#undef` itself (see #122).
#ifndef OKAKI_TESTING_ASSERT_LIVENESS_H
#define OKAKI_TESTING_ASSERT_LIVENESS_H

#undef NDEBUG

#include <cassert>
#include <cstdio>

namespace okaki::testing {
namespace detail {

// The counter behind the liveness probe. One instance per program, because
// inline functions have a single entity across translation units.
inline int& probe_evaluations() noexcept {
    static int evaluations = 0;
    return evaluations;
}

}  // namespace detail

// Increments the probe counter and returns its new value.
inline int bump_assert_probe() noexcept {
    return ++detail::probe_evaluations();
}

// True when this translation unit still evaluates assert conditions. Only a
// live `assert` calls `bump_assert_probe`, so the count is the observable
// evidence: with `NDEBUG` in effect the condition disappears, the counter
// stays put, and this returns false -- which is exactly the regression
// `guard_assertions_are_live` turns into a failing test.
inline bool assertions_are_live() noexcept {
    const int before = detail::probe_evaluations();
    assert(bump_assert_probe() > 0);
    return detail::probe_evaluations() == before + 1;
}

// `assertions_are_live` as a guard clause for a test's `main`: returns 0 when
// assertions are live, 1 when they have been compiled out (with a diagnostic
// on stderr, because a silent zero exit is indistinguishable from a pass).
[[nodiscard]] inline int guard_assertions_are_live() noexcept {
    if (assertions_are_live()) {
        return 0;
    }
    std::fputs("okaki test error: assertions are compiled out in this "
               "translation unit; NDEBUG must not reach engine tests (see #122)\n",
               stderr);
    return 1;
}

}  // namespace okaki::testing

#endif  // OKAKI_TESTING_ASSERT_LIVENESS_H