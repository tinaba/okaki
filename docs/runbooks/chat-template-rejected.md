# Chat template rejected on model load

## Codes covered

`OKK-TPL-FAMILY-UNSUPPORTED`, `OKK-TPL-UNSUPPORTED`, `OKK-TPL-LIMIT`, `OKK-TPL-MALFORMED`

## Symptom

A model is rejected at registration (or import into the one active model
instance returns HTTP 422) with one of:

| Code | Meaning |
|---|---|
| `OKK-TPL-FAMILY-UNSUPPORTED` | The model's chat-template family (`general.architecture`) is not listed as `supported` in `schema/templates/support-matrix.yaml` — either the family is absent from the matrix or its row is still `awaiting-corpus`, so okaki has no sampled evidence that the family's templates stay within the subset. |
| `OKK-TPL-UNSUPPORTED` | The template uses a statement, expression, filter, or name that is outside the subset in `schema/templates/jinja-subset.yaml` — for example `{% macro %}`, arithmetic, slicing, a method call, a filter like `sort`, or the Jinja `loop` object. |
| `OKK-TPL-LIMIT` | The template is deeper or larger than the parse ceiling: nesting beyond 16 levels, more than 4096 statements, or more than 16384 AST nodes. |
| `OKK-TPL-MALFORMED` | The template is not well-formed: an unterminated `{{` or `{%`, an unterminated or badly escaped string literal, an empty expression, or an unclosed or mismatched block. |

No model instance is created and no chat is served. The rejection is
deterministic: the same template bytes always produce the same code, because
parsing happens once at load and the rendered result is never guessed.

## Why this gate exists

A chat template controls how conversation history is turned into prompt bytes.
Getting it wrong does not fail loudly — it produces plausible but wrong tokens,
and the model answers as if the user had said something else (design §7.3).
So okaki supports a *documented subset* of Jinja and refuses everything else
instead of approximating it: a silently dropped `{% macro %}` or a mis-evaluated
arithmetic expression is worse than a rejected model.

The support matrix is data, not code: `schema/templates/jinja-subset.yaml` is
the normative construct list and `schema/templates/support-matrix.yaml` maps
model families to sampled evidence, and the parser is written against the
first. The four codes separate the operator's real questions — "has this
family been sampled at all?", "does this model ship a template okaki can
run?", "is it too big?", or "is it broken?" — because the fixes differ.

There is no flag that accepts an unsupported template. Adding one would defeat
the control.

## Procedure

1. Read the rejected construct. The audit log records the code and the
   template digest; the engine also reports which construct it stopped on.

   ```sh
   okakictl models list --verbose
   okakictl admin audit --tail | grep OKK-TPL
   ```

2. Compare it with the documented subset:

   ```sh
   # What is supported, and what is explicitly not.
   sed -n '1,40p' schema/templates/jinja-subset.yaml
   ```

   Most rejections are one of two shapes: the model ships a Jinja feature okaki
   deliberately excludes (`macro`, `set`, `include`, arithmetic, slicing,
   `loop.index`, the `sort`/`map`/`items` filters), or the template asks for a
   Python builtin (`range`, `dict`, `self`) that is never available.

3. For `OKK-TPL-FAMILY-UNSUPPORTED`, the rejection is about the family, not
   the template's contents — the engine never parsed a template from an
   unsampled family:

   ```sh
   # Is the model's `general.architecture` in the matrix, and with what status?
   grep -A2 "id:" schema/templates/support-matrix.yaml
   ```

   Two cases, no runtime override for either:

   - **The family row is `awaiting-corpus`.** Template sampling for that
     family is tracked in issue #105 (conformance corpus). The model cannot be
     registered until the row moves to `supported` with recorded samples.
   - **The family is absent from the matrix.** That is a deliberate gap, not a
     missing line to paste in: adding a row is a data change that follows the
     sampling procedure at the top of `schema/templates/support-matrix.yaml`,
     never a convenience edit to unblock one model.

4. For `OKK-TPL-UNSUPPORTED`, decide between the two real options:

   - **Pick a model whose template is within the subset.** Many chat templates
     published for a model reduce to `{% if %}`, `{% for %}`, string literals,
     `+`, and a handful of filters. Check the model card or the GGUF metadata
     before importing.
   - **Extend the subset deliberately.** That is a scope change: it needs an
     issue, an entry in `schema/templates/jinja-subset.yaml`, a conformance
     vector, and the parser change, in that order. Never widen the parser first.

5. For `OKK-TPL-LIMIT`, the ceiling is a bound on parse work, not on model
   quality. Confirm which ceiling fired from the reported status:

   ```sh
   okakictl admin status | jq .limits
   ```

   A template nested deeper than 16 or larger than 4096 statements is unusual
   enough to be worth reading. Raising a ceiling is a documented capacity
   change and goes through an issue and a design note, not a runtime flag.

6. For `OKK-TPL-MALFORMED`, the template is damaged or was generated for a
   different engine. Do not edit it in place and do not re-import the same
   bytes:

   ```sh
   # Re-acquire the model and verify its digest against the publisher's.
   okakictl models add --path <path-to-file>
   ```

   If a digest-verified model still reports this code, the template value in
   the GGUF is itself malformed. Capture a diagnostic bundle and escalate; do
   not relax the parser.

7. Every rejection is written to the audit log with the code, the model, and
   the template digest, so the decision to run a different model is auditable.

## Escalation

Escalate to the engine owner with a diagnostic bundle when:

- a widely used model whose template is plainly within the subset is rejected
  (a parser defect, and a blocking bug against TF-02);
- the same template alternates between accepted and rejected, which would mean
  parsing is not deterministic;
- a legitimate template is rejected as too large and no comparable model
  exists (a capacity decision, not an operational one).

Do not resolve any of these by widening the supported subset at runtime or by
falling back to a hand-written prompt.