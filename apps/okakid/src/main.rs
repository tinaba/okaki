//! `okakid` — the okaki control plane.
//!
//! M0 scaffold only: the binary builds and reports itself, then exits non-zero
//! because no control-plane shell exists yet. The fail-closed shell is M1
//! (PR-009…PR-015). Registry codes are never emitted here — engine-spawn codes
//! belong to the supervisor (PB-05).

fn main() {
    println!(
        "okakid {} — control plane scaffold (Milestone M1 will implement the shell)",
        env!("CARGO_PKG_VERSION")
    );
    std::process::exit(1);
}
