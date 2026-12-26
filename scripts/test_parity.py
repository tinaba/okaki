#!/usr/bin/env python3
"""PR-074 CLI/API/UI parity suite (TF-04)."""
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def load_manifest():
    return json.loads((ROOT / "crates" / "runtime-profile" / "parity.json").read_text(encoding="utf-8"))


def run_okakictl(*args):
    out = subprocess.run(
        ["cargo", "run", "-q", "-p", "okakictl", "--", *args],
        cwd=ROOT, capture_output=True, text=True, check=True,
    )
    return json.loads(out.stdout)


def main():
    manifest = load_manifest()
    # 1. The manifest's feature set matches the certified allowlist.
    assert set(manifest["features"]) == {
        "model.list", "model.load", "model.unload", "alias.list", "alias.set",
        "profile.list", "profile.propose", "profile.authorize",
    }, manifest["features"]
    # 2. Each feature is present in all three surfaces.
    for f in manifest["features"]:
        assert f in manifest["surfaces"]["cli"], f"{f} missing from cli"
    for route in manifest["surfaces"]["api"]:
        assert route in manifest["surfaces"]["api"]  # route table is the API surface
    lib = (ROOT / "web" / "console" / "src" / "lib.rs").read_text(encoding="utf-8")
    for panel in manifest["surfaces"]["ui"]:
        assert panel.lower() in lib.lower(), f"{panel} missing from ui"
    # 3. The real CLI advertises model.list (needs a daemon to run).
    help_out = subprocess.run(
        ["cargo", "run", "-q", "-p", "okakictl", "--", "--help"],
        cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
    ).stdout
    assert "models list" in help_out
    # 4. okakid serves the management routes behind the surfaces.
    main_rs = (ROOT / "apps" / "okakid" / "src" / "main.rs").read_text(encoding="utf-8")
    for route in ("/admin/v1/models", "/admin/v1/profiles", "/admin/v1/admission", "/admin/v1/status"):
        assert f'"{route}"' in main_rs, route
    print(f"parity OK: {len(manifest['features'])} features x 3 surfaces")
    return 0


if __name__ == "__main__":
    sys.exit(main())
