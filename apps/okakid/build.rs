//! Embed the Trunk-built console (`web/console/dist/`) into `okakid`
//! (PR-070, design §2.1). The generated module is emitted to `$OUT_DIR` and
//! included by `main.rs` via `include!`; it carries the index HTML plus the
//! hashed `.js`/`.wasm` asset payloads, so the console is served same-origin
//! from `/` with no external files and no network fetch at build time.
//!
//! Run `trunk build --release` in `web/console` before `cargo build` (the
//! CI `console` job does this). Without a `dist/`, the index embeds empty
//! and `okakid` serves a build hint instead of failing the daemon.

use std::env;
use std::fs;
use std::path::PathBuf;

fn main() {
    let dist = PathBuf::from("../../web/console/dist");
    let index_path = dist.join("index.html");
    let index = fs::read_to_string(&index_path).unwrap_or_default();

    // Asset names referenced as `"/<name>"` in the generated index (the
    // wasm-bindgen JS shim and the `.wasm` payload), in first-seen order.
    let mut names: Vec<&str> = Vec::new();
    let mut rest = index.as_str();
    while let Some(open) = rest.find('"') {
        let after = &rest[open + 1..];
        let Some(close) = after.find('"') else { break };
        let token = &after[..close];
        if token.starts_with('/') && token.ends_with(".js")
            || token.starts_with('/') && token.ends_with(".wasm")
        {
            let name = &token[1..];
            if !names.contains(&name) {
                names.push(name);
            }
        }
        rest = &after[close + 1..];
    }

    let mut out = String::new();
    out.push_str("pub const CONSOLE_INDEX: &str = ");
    out.push_str(&format!("{:?};\n", index));
    out.push_str("pub const CONSOLE_ASSET_NAMES: &[&str] = &[");
    for name in &names {
        out.push_str(&format!("{:?}, ", name));
    }
    out.push_str("];\n");
    out.push_str("pub fn console_asset_bytes(name: &str) -> Option<&'static [u8]> {\n    ");
    for (i, name) in names.iter().enumerate() {
        if let Ok(bytes) = fs::read(dist.join(name)) {
            let list = bytes
                .iter()
                .map(u8::to_string)
                .collect::<Vec<_>>()
                .join(", ");
            let head = if i == 0 { "if" } else { "else if" };
            out.push_str(&format!(
                "{} name == {:?} {{\n        Some(&[{}])\n    }} ",
                head, name, list
            ));
        }
    }
    if names.is_empty() {
        out.push_str("    let _ = name;\n    None\n}\n");
    } else {
        out.push_str("else { None }\n}\n");
    }

    let out_dir = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    fs::write(out_dir.join("console_generated.rs"), out).unwrap();
    println!("cargo:rerun-if-changed={}", index_path.display());
    for name in &names {
        println!("cargo:rerun-if-changed={}", dist.join(name).display());
    }
}
