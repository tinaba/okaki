#!/usr/bin/env python3
"""Generate SPDX-JSON SBOMs for PR-087 (OSS-002/003/006).

Outputs:
  docs/sbom/rust.spdx.json   - every package in Cargo.lock (parsed directly, toolchain-independent)
  docs/sbom/vcpkg.spdx.json  - every dependency declared in engine/vcpkg.json

Both outputs are generated files: never hand-edit them; regenerate with
`python3 scripts/gen_sbom.py` and gate drift with `python3 scripts/gen_sbom.py --check`
(wired into the CI codegen-drift job). Distribution policy (OSS-006) is recorded in
docs/sbom/THIRD-PARTY-NOTICES.md: OS/driver-provided libraries and official runtime
installations are not bundled; only verified redistributable runtimes are bundled.

Deterministic: packages are sorted by (name, version) and the document has no
timestamps, so `--check` is a pure reproducibility gate.
"""

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SBOM_DIR = ROOT / "docs" / "sbom"
RUST_SBOM = SBOM_DIR / "rust.spdx.json"
VCPKG_SBOM = SBOM_DIR / "vcpkg.spdx.json"


def rust_sbom() -> dict:
    # Parse Cargo.lock directly (not `cargo metadata`) so the package set and
    # fields are identical on every toolchain/platform -- `cargo metadata`
    # normalises author/license strings differently across cargo versions,
    # which made the drift gate flaky between local and CI generation.
    lock = (ROOT / "Cargo.lock").read_text(encoding="utf-8")
    packages = []
    for block in lock.split("[[package]]")[1:]:
        fields = dict(
            line.split(" = ", 1)
            for line in block.strip().splitlines()
            if " = " in line and line.split(" = ", 1)[0] in ("name", "version", "source")
        )
        if "name" in fields and "version" in fields:
            packages.append(
                {
                    "name": fields["name"].strip('"'),
                    "version": fields["version"].strip('"'),
                    "source": fields.get("source", "").strip('"') or None,
                }
            )
    elements = []
    for pkg in sorted(packages, key=lambda p: (p["name"], p["version"])):
        elements.append(
            {
                "SPDXID": f"SPDXRef-Package-{pkg['name']}-{pkg['version']}",
                "name": pkg["name"],
                "versionInfo": pkg["version"],
                "supplier": "Organization: unknown",
                "downloadLocation": pkg.get("source") or "NOASSERTION",
                "filesAnalyzed": False,
                "licenseConcluded": "NOASSERTION",
            }
        )
    return {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": "okaki",
        "documentNamespace": "https://github.com/tinaba/okaki",
        "creationInfo": {"creators": ["Organization: okaki"], "created": "1970-01-01T00:00:00Z"},
        "packages": elements,
        "hasExtractedLicensingInfos": [],
        "documentDescribes": [
            f"SPDXRef-Package-{p['name']}-{p['version']}" for p in packages if not p.get("source")
        ],
    }


def vcpkg_sbom() -> dict:
    manifest = json.loads((ROOT / "engine" / "vcpkg.json").read_text(encoding="utf-8"))
    elements = []
    for dep in manifest.get("dependencies", []):
        name = dep if isinstance(dep, str) else dep["name"]
        elements.append(
            {
                "SPDXID": f"SPDXRef-Package-{name}",
                "name": name,
                "versionInfo": "NOASSERTION",
                "supplier": "Organization: vcpkg",
                "downloadLocation": "https://github.com/microsoft/vcpkg",
                "filesAnalyzed": False,
                "licenseConcluded": "NOASSERTION",
            }
        )
    return {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": "okaki-engine",
        "documentNamespace": "https://github.com/tinaba/okaki",
        "creationInfo": {"creators": ["Organization: okaki"], "created": "1970-01-01T00:00:00Z"},
        "packages": elements,
        "hasExtractedLicensingInfos": [],
        "documentDescribes": [f"SPDXRef-Package-{manifest['name']}"],
    }


def render(doc: dict) -> str:
    return json.dumps(doc, indent=2, sort_keys=False) + "\n"


def generate(check: bool) -> int:
    SBOM_DIR.mkdir(parents=True, exist_ok=True)
    for path, doc in ((RUST_SBOM, rust_sbom()), (VCPKG_SBOM, vcpkg_sbom())):
        text = render(doc)
        if check:
            if not path.exists() or path.read_text(encoding="utf-8") != text:
                print(f"{path.relative_to(ROOT)} is stale; run `python3 scripts/gen_sbom.py`", file=sys.stderr)
                return 1
        else:
            path.write_text(text, encoding="utf-8", newline="\n")
            print(f"wrote {path.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(generate(check="--check" in sys.argv[1:]))
