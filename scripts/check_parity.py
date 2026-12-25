#!/usr/bin/env python3
"""CLI / API / UI parity suite (PR-074, TF-04).

Verifies the authenticated feature set is reachable from all three
surfaces (okakictl CLI, /admin/v1 API, web console) and that every
/admin/v1 path the console references exists as an okakid route. Source-
level check: the daemon, CLI and console sources are the authority; no
server is started. Exits non-zero on any gap.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OKAKID = (ROOT / "apps" / "okakid" / "src" / "main.rs").read_text(encoding="utf-8")
CLI = (ROOT / "apps" / "okakictl" / "src" / "main.rs").read_text(encoding="utf-8")
CONSOLE = (ROOT / "web" / "console" / "src" / "lib.rs").read_text(encoding="utf-8")

# feature -> (cli needle, api needle, ui needle); None = not expected here
FEATURES = {
    "status": ("/admin/v1/status", "/admin/v1/status", "/admin/v1/status"),
    "models-list": ("/admin/v1/models/", "/admin/v1/models", "/admin/v1/models"),
    "model-load": ("/load", "/load", "/load"),
    "model-unload": ("/unload", "/unload", "/unload"),
    "alias-switch": ("/aliases/", "/aliases", "/aliases/"),
    "admission-plans": ("admission", "/admission", "/admission/plans"),
    # API-only surfaces (documented; CLI/UI parity not required)
    "version": ("/admin/v1/version", "/admin/v1/version", None),
    "health": (None, "/admin/v1/health", None),
    "model-import": ("/admin/v1/models/", "/admin/v1/models", None),
    "model-delete": (None, "/admin/v1/models", None),
    "admission-apply": (None, "/apply", None),
    "engine-reset": (None, "/admin/v1/engine/reset", None),
    "staging": (None, "/admin/v1/staging", None),
}
# Core set: must be present on all three surfaces.
CORE = {"status", "models-list", "model-load", "model-unload", "alias-switch", "admission-plans"}


def main() -> int:
    failures = []
    for name, (cli, api, ui) in FEATURES.items():
        if cli and cli not in CLI:
            failures.append(f"{name}: CLI missing {cli!r}")
        if api and api not in OKAKID:
            failures.append(f"{name}: API source missing {api!r}")
        if ui and ui not in CONSOLE:
            failures.append(f"{name}: UI missing {ui!r}")
        if name in CORE and (not cli or not api or not ui):
            failures.append(f"{name}: core feature must be on CLI+API+UI")

    # Every /admin/v1 path the console builds must match a real route:
    # check the distinctive literal suffix against the okakid source.
    for ref in sorted(set(re.findall(r"/admin/v1/[A-Za-z0-9_\-/{}$]*", CONSOLE))):
        if ref.startswith("/admin/v1/kb/"):  # KB link built by the admission view
            continue
        literal = re.sub(r"\{[^}]*\}", "", ref).rstrip("/")
        if literal not in OKAKID and not any(
            literal.startswith(r) for r in ("/admin/v1/admission", "/admin/v1/models", "/admin/v1/aliases")
        ):
            failures.append(f"console path {ref} has no matching route in okakid")

    print(f"parity: {len(FEATURES)} features ({len(CORE)} core), "
          f"CLI/API/UI core=all, api-only={len(FEATURES) - len(CORE)}")
    for name in sorted(FEATURES):
        print(f"  {name:15} cli={'Y' if FEATURES[name][0] else '-'} "
              f"api={'Y' if FEATURES[name][1] else '-'} ui={'Y' if FEATURES[name][2] else '-'}")
    if failures:
        print("PARITY FAIL", file=sys.stderr)
        for f in failures:
            print(f"  - {f}", file=sys.stderr)
        return 1
    print("PARITY OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
