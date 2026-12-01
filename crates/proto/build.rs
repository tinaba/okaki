//! Generates Rust types from `proto/` at build time.
//!
//! `proto/` is the single source of truth (design §14.1): both toolchains
//! generate from the same schema, and the CI inventory gate (PR-007) fails if
//! the schema changes without the golden descriptor inventory being updated.

use std::{io, path::PathBuf};

fn main() -> io::Result<()> {
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let proto_root = manifest
        .parent()
        .and_then(|p| p.parent())
        .unwrap()
        .join("proto");
    println!("cargo::rerun-if-changed={}", proto_root.display());

    let mut files = Vec::new();
    let mut stack = vec![proto_root.join("okaki")];
    while let Some(dir) = stack.pop() {
        for entry in std::fs::read_dir(&dir)? {
            let path = entry?.path();
            if path.is_dir() {
                stack.push(path);
            } else if path.extension().and_then(|e| e.to_str()) == Some("proto") {
                files.push(path);
            }
        }
    }
    files.sort();

    tonic_build::configure()
        .build_client(true)
        .build_server(true)
        .compile_protos(&files, &[&proto_root])?;
    Ok(())
}
