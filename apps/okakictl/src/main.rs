//! `okakictl` — the okaki administration CLI (design §2.1, PB-11).
//!
//! M0 scaffold only: the CLI's only rule is that it is a client of the
//! management API, never a second implementation of control-plane logic.
//! Command surfaces arrive in M9 (PR-063…PR-068).

fn main() {
    println!(
        "okakictl {} — administration CLI scaffold (M0)",
        env!("CARGO_PKG_VERSION")
    );
}
