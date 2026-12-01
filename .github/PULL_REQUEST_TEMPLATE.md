<!--
Thank you for contributing! Describe your change below; the sections here
mirror what reviewers look for when triaging a pull request.
-->

## Description

<!--
What does this pull request do, and why?

- Explain the problem being solved or the feature being added.
- Link related issues: use `Fixes #123` / `Closes #123` to close them automatically,
  or `Relates to #123` / `Refs #123` to link them without closing.
- For requirements-driven work, reference the requirement ID(s)
  (e.g. `Implements MEM-004`).
-->

## Type of Change

<!-- Check all that apply. -->

- [ ] Bug fix (non-breaking change that resolves incorrect behavior)
- [ ] New feature (non-breaking change that adds functionality)
- [ ] Performance improvement
- [ ] Refactoring (no functional change)
- [ ] Documentation only
- [ ] Build, CI, or tooling change
- [ ] Breaking change (fix or feature that would require users to change their usage, configuration, or data)

## Motivation and Context

<!--
Why is this change needed? What alternatives did you consider, and why were
they rejected? Is this related to a design decision recorded in `docs/`?
-->

## How Has This Been Tested?

<!--
Describe how you verified this change. Include commands and results.

Examples:
- `make test` (or the equivalent test command) — all tests pass locally.
- Added/updated unit tests covering ...
- Manual inference run on GPU: <GPU model, driver version, OS>
- Memory/throughput benchmarks before vs. after (for performance changes).

If your change has performance or memory implications, include before/after
measurements. If anything could not be tested locally, say so explicitly so
reviewers know what remains unverified.
-->

- [ ] Unit / integration tests added or updated
- [ ] Manually tested on a certified GPU configuration
- [ ] Not applicable (documentation only)

## Checklist

<!-- Ensure each item is complete before requesting review. -->

- [ ] My changes are focused on a single concern; unrelated changes are split out
- [ ] I have self-reviewed the diff and removed debugging or dead code
- [ ] Code follows the project style and conventions
- [ ] Tests pass locally, and new behavior is covered by tests where practical
- [ ] Documentation, comments, and (if applicable) requirement traceability are updated
- [ ] No new warnings, errors, or regressions introduced
- [ ] Breaking changes are documented above, including migration guidance

## Additional Information

<!--
Optional. Add screenshots, logs, benchmark tables, design links, or anything
else that helps reviewers. For inference-output changes, note determinism
behavior (e.g. identical output across runs / seeds).
-->
