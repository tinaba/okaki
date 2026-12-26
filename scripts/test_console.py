#!/usr/bin/env python3
"""PR-070 console asset checks."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def main():
    html = (ROOT / "web" / "console" / "index.html").read_text(encoding="utf-8")
    assert 'rel="rust"' in html
    assert '<body>' in html
    lib = (ROOT / "web" / "console" / "src" / "lib.rs").read_text(encoding="utf-8")
    assert '"/admin/v1/status"' in lib and '"/admin/v1/models"' in lib
    assert '"/admin/v1/profiles"' in lib and '"/admin/v1/admission/plans"' in lib
    assert "/admin/v1" in (ROOT / "apps" / "okakid" / "src" / "main.rs").read_text(encoding="utf-8")
    print("console OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
