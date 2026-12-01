# Jinja template language documentation

```yaml
reference_id: jinja2-docs
canonical_url: https://jinja.palletsprojects.com/en/stable/
name: Jinja template language documentation
category: standard
reviewed_revision: "3.1.6 (latest release on PyPI and pallets/jinja at observation; repo HEAD not independently verified)"
license_at_revision: "BSD-3-Clause (observed on pallets/jinja repository at observation; the documentation site itself carries no license statement — legal review required before any derivative documentation)"
reviewed_at: 2026-12-01
reviewed_materials:
  - https://jinja.palletsprojects.com/en/stable/
design_topics:
  - chat-template subset definition (design §7.3)
  - template security policy (M3)
code_copied: false
identifiers_copied: false
document_text_copied: false
independent_specification_created: true
related_decisions:
  - design §7.3 chat-template subset (supported grammar restricted by okaki's own specification)
reviewer: PSE (M0 review)
```

okaki implements only the chat-template subset it specifies itself; full Jinja
is not supported and no template-engine code is reused (REF-002).
