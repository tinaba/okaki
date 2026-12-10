# Tokenizer rejected on model load

## Codes covered

`OKK-TKN-MERGE-DEPENDENT`, `OKK-TKN-UNSUPPORTED`, `OKK-TKN-MALFORMED`

## Symptom

A model is imported successfully, but loading it into the one active model
instance returns HTTP 422 with one of:

| Code | Meaning |
|---|---|
| `OKK-TKN-MERGE-DEPENDENT` | The model carries `tokenizer.ggml.merges`, so its vocabulary is only defined once merge pairs are applied. Okaki has no merge application, so the vocabulary it would read is not the model's vocabulary. |
| `OKK-TKN-UNSUPPORTED` | The model declares tokenizer metadata okaki does not implement — `tokenizer.ggml.added_tokens` entries that sit outside the embedded vocabulary, or a `tokenizer.ggml.pre` pre-tokenizer outside the bounded subset documented in design §7.3 (§16 OD-11). |
| `OKK-TKN-MALFORMED` | The tokenizer metadata is missing or does not line up with itself: no `tokenizer.ggml.tokens`, `scores` or `token_type` whose length differs from the vocabulary, a token type outside the format's set, or a special token id past the end of the vocabulary. |

No model instance is created and no chat is served. Tokenisation happens once
at load and is never re-derived per request, so the same file always produces
the same code. For the pre-tokenizer case of `OKK-TKN-UNSUPPORTED` the refusal
comes at registration (design §8 step 4 VERIFY), not at first use: the model's
actual `tokenizer.ggml.pre` regex is checked against the documented subset at
load, and a model outside it is refused rather than split byte-level.

## Why this gate exists

A tokenizer decides which byte sequences become which ids. Getting it wrong
does not fail loudly: the model still runs, still returns text, and the text is
wrong in ways that look like a quality problem rather than a defect. A BPE
vocabulary read without its merge table is the clearest case — every merge pair
is silently dropped, so words split into their fragments and the output
degrades with no error anywhere (design §7.3).

So okaki loads only a tokenizer it can run exactly, and refuses the rest:

- `merges` present → the vocabulary depends on merge application, which is not
  implemented (OD-10). Refused rather than approximated.
- `added_tokens` present → the model added tokens after training that are not
  recoverable from the embedded vocabulary. Refused as unsupported.
- `tokenizer.ggml.pre` outside the bounded pre-tokenizer subset → okaki cannot
  run the model's pre-tokenizer exactly, and a wrong split mis-tokenizes as
  silently as a dropped merge. Refused as unsupported (OD-11); there is no
  byte-level fallback split.
- everything else about the tokenizer metadata is shape-checked, because a
  length mismatch or an out-of-range id means the file and its metadata are not
  describing the same model.

`tokenizer.ggml.model` (the *family*: `llama`, `replit`, `gpt2`, `rwkv`) is
**reported, never pinned**. Okaki refuses on what the metadata actually
declares, not on a list of family names it recognises, so a new or renamed
family is refused by a missing capability rather than by an allowlist entry
somebody forgot to add.

There is no flag that loads a merge-dependent vocabulary. Adding one would
defeat the control.

## Procedure

1. Read the code and the file that produced it:

   ```sh
   okakictl models list --verbose
   okakictl admin audit --tail | grep OKK-TKN
   ```

2. Inspect what the file actually declares. The GGUF metadata is readable
   without loading the model:

   ```sh
   # Tokenizer keys present in the file, with their element counts.
   okakictl models inspect <model> --metadata | grep tokenizer
   ```

3. For `OKK-TKN-MERGE-DEPENDENT`, the model needs a merge implementation that
   does not exist yet. The options are:

   - **Pick a model whose vocabulary is atomic.** Small and vocab-only models
     are the reliable case; most SentencePiece and BPE models ship `merges`.
   - **Wait for merge support.** It is tracked as its own unit of work behind
     the merge-ordering decision (OD-10). Do not hand-edit the file to drop
     `merges`: that produces a file that loads and mis-tokenizes, which is
     strictly worse than this rejection.

4. For `OKK-TKN-UNSUPPORTED` with added tokens, the model extended its
   vocabulary after training. Re-acquire the model as published, or choose one
   okaki's certified list covers. Do not delete the key to make it load — the
   ids the file assigns would no longer match the weights.

5. For `OKK-TKN-UNSUPPORTED` with a `tokenizer.ggml.pre` outside the subset,
   read the value out of the model card or the GGUF metadata and compare it
   with the bounded pre-tokenizer subset in design §7.3. The two real options:

   - **Pick a model whose tokenizer family and pre-tokenizer rule set the
     documented subset covers.** The subset data file names what is supported.
   - **Extend the subset deliberately.** That is a scope change: it needs an
     issue, a subset data-file entry, a conformance vector, and the tokenizer
     change, in that order. There is no flag that accepts an unsupported
     pre-tokenizer, and okaki never falls back to a byte-level split.

6. For `OKK-TKN-MALFORMED`, the metadata is internally inconsistent. Do not
   repair it in place and do not re-import the same bytes:

   ```sh
   okakictl models add --path <path-to-file>   # after re-acquiring from the publisher
   ```

   If a freshly acquired file still reports this code, capture a diagnostic
   bundle and escalate; the conversion, not okaki, is at fault.

7. Every rejection is written to the audit log with the code and the model, so
   the decision to run a different model is auditable.

## Escalation

Escalate to the engine owner with a diagnostic bundle when:

- a model on okaki's certified list is rejected (a defect in the metadata
  reader, and a blocking bug against RT-MOD-006);
- a model whose `tokenizer.ggml.pre` is plainly within the documented subset
  is rejected with `OKK-TKN-UNSUPPORTED` (a pre-tokenizer gate defect, and a
  blocking bug against RT-MOD-006/011);
- the same file alternates between accepted and rejected, which would mean the
  vocabulary is not being read deterministically;
- a model is rejected because a special token id sits one past the end of the
  vocabulary, which usually means the vocabulary itself was truncated in
  conversion rather than that the id is wrong.

Do not resolve any of these by loading the vocabulary without its merges, by
dropping keys from the file, by splitting byte-level, or by falling back to a
different tokenizer.