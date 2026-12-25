# OD-1 Spike: Leptos vs Dioxus CSR (PR-069 / #81)

**Decision ID:** OKK-DEC-20261225-01
**Date:** 2026-12-25
**Scope:** time-boxed comparison only — no implementation code in this PR.
**Decision:** Leptos CSR (signal-based, fine-grained reactivity), built with
Trunk, served by `okakid` on the same origin as the management API.

## Comparison

| Criterion | Leptos | Dioxus |
|---|---|---|
| Rendering model | Fine-grained signals; DOM updates only for changed signals — suits health/status polling at 1 Hz without re-rendering the whole view | Virtual-DOM diffing (DX DOM); simpler mental model, coarser updates |
| Build | Trunk v0.22.3 verified locally (`wasm32-unknown-unknown` target installed; `trunk build --release` path exercised in PR-070) | Trunk also supported; no build advantage |
| okakid same-origin serving | Static assets embedded via `include_str!` / generated `dist/` into `okakid`; loopback-only binding unchanged (design §2.1) | Same mechanism; no advantage |
| Bundle size | Smallest signal-based output; expected under the M10 budget (measured in PR-070) | Larger runtime for the same views |
| Maintainability | Signal/resource primitives map directly onto the status/admission view models; two-way binding is opt-in | Component/hook model is familiar; virtual-DOM abstraction leaks less into data-fetch code |
| License | MIT | Apache-2.0 |
| Maturity / risk | v0.8.x observed (2026-12-01); ecosystem is the reference implementation of fine-grained reactivity in Rust | v0.7.x observed; broader macro ergonomics, but the virtual-DOM layer is an extra moving part for a read-mostly console |

## Chosen option / alternative / rationale / risk

- **Chosen (recommendation):** Leptos CSR + Trunk, embedded in `okakid`.
- **Alternative:** Dioxus CSR + Trunk.
- **Reason:** the console is read-mostly with frequent small status updates
  (quarantine, restart count, VRAM holder); fine-grained signals update only
  the affected DOM nodes, keeping the management-API fetch loop cheap and the
  "zero business logic" exit criterion easier to audit.
- **Risk:** Leptos' signal API has a steeper learning curve than Dioxus'
  virtual-DOM model. Mitigation: console code is confined to `web/console/`;
  a Dioxus fallback remains possible without touching the management API,
  because the views consume only the published `/admin/v1/*` JSON shapes.

## Confirmation

Framework selection is recorded here as a decision; final confirmation is
deferred to human merge of PR-070 (per the high-risk rule: no unapproved
framework commitment in the nightly batch).
