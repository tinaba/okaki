# Credential intake for gated models

## Codes covered

`OKK-CRED-CONFIG-KEY`, `OKK-CRED-MISSING`, `OKK-CRED-BEARER-REUSED`

## Symptom

A gated-model acquisition or a config load fails with HTTP 422 (or 409 for
bearer replay) and one of:

| Code | Meaning |
|---|---|
| `OKK-CRED-CONFIG-KEY` | The config file carries a credential-pattern key name (`hf_token`, `api_key`, `password`, ...) with a string value. okaki refuses the whole config because credentials never live in TOML. The refusal lists the offending key paths only. |
| `OKK-CRED-MISSING` | A gated model was requested but no credential was supplied through an allowed intake path (environment variable or interactive prompt). |
| `OKK-CRED-BEARER-REUSED` | A request-time-only bearer presented to the management API was already consumed by one acquisition; bearers are single-use. |

## Why this gate exists

A gated-model token is a credential with the operator's publisher account
behind it. If tokens could live in config files, they would leak through every
channel configs leak through: backups, preset expansions, `config show`,
support bundles, and copy-paste diagnostics. So okaki enforces exactly three
intake paths (design §8 step 2 PRECHECK, review PM-01) and refuses everything
else:

1. **Environment variable** — `OKAKI_<PROVIDER>_TOKEN`, e.g. `OKAKI_HF_TOKEN`.
2. **Interactive prompt** — the CLI asks at acquisition time with echo
   suppression; the value is never written anywhere.
3. **Request-time-only bearer** — the management API accepts a bearer for one
   acquisition only; it is consumed, never stored, and replay fails.

Credentials are never written to config, logs, manifests, or bundles
(SEC-005) and never echoed in command output. The refusal messages name key
paths and code identifiers only — never values — so pasting a rejection into
a support ticket is safe. There is no flag that stores a token or accepts it
from the config file; adding one would defeat the control (OD-4 defers only
DPAPI-protected handles, a future option, not config storage).

## Procedure

1. Read the code and what triggered it:

   ```sh
   okakictl admin audit --tail | grep OKK-CRED
   ```

2. For `OKK-CRED-CONFIG-KEY`, open the config file at the path in the message
   (`okakictl config path`) and **delete** the listed key(s) — do not rename
   them to something that passes the scan; the credential does not belong in
   the file at all. Then supply it through an allowed path (step 3).

3. Supply the credential through one of the three intake paths:

   ```powershell
   # Path 1: environment variable (recommended for unattended runs)
   $env:OKAKI_HF_TOKEN = "<token from the publisher>"

   # Path 2: interactive prompt — okakictl asks when the model is gated
   okakictl models add <source-ref>

   # Path 3: request-time bearer for a single acquisition via the API
   # (curl -H "Authorization: Bearer <token>" ...; single use)
   ```

   Rotate the token first if it was ever written into the config file — treat
   a pasted token as compromised.

4. For `OKK-CRED-MISSING`, no credential was reachable at acquisition time.
   Set the provider variable in the same shell/service context that runs
   `okakid`, or run `okakictl models add` interactively. Empty variables count
   as missing.

5. For `OKK-CRED-BEARER-REUSED`, the bearer was already used for one
   acquisition. Requested a second model or retrying? Present a fresh bearer;
   automation should hold the token outside the request path (path 1) rather
   than re-sending a consumed bearer.

6. Verify the token works against the publisher before bulk acquisitions:

   ```sh
   okakictl models precheck <source-ref>   # auth requirement evaluation
   ```

## Escalation

Escalate to the security owner when:

- a credential value appears in any okaki output, log, audit record, manifest,
  or bundle (a SEC-005 violation — blocking, capture nothing containing the
  value);
- a config file with a plainly non-credential key (for example a numeric
  counter) is refused with `OKK-CRED-CONFIG-KEY` (a scan false positive);
- `OKAKI_<PROVIDER>_TOKEN` is set in the environment but acquisition still
  reports `OKK-CRED-MISSING` (an intake wiring defect);
- a bearer is accepted twice or survives across acquisitions (a
  single-use-enforcement defect against review PM-01).

Do not resolve any of these by moving tokens into the config file, by adding
an "allow insecure token" flag, or by logging the token to debug the intake.