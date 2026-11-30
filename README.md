# okaki
Run LLM models on consumer local

## Development

Requirements are defined in [`docs/requirements.md`](docs/requirements.md).
Documentation governance from that specification is enforced in CI
([`.github/workflows/docs.yml`](.github/workflows/docs.yml)):

- **Requirements lint and export** — `python3 scripts/validate_requirements.py docs/requirements.md --export build/requirements.json`
  checks unique requirement IDs (DOC-001), no `should` as a controlling verb in
  P0 requirements (section 1.3), no unresolved `TBD`/`TODO` placeholders (DOC-004),
  English-only normative text (section 1.2), and acceptance/verification-matrix
  table schemas, then produces the machine-readable export required by DOC-005.
- **Pull-request policy** — pull requests that change the requirements
  specification must reference the affected requirement IDs in the title or
  body so traceability updates are reviewed together with the change (DOC-002).
