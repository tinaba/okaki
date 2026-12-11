# Model Selection and Routing

**Load when:** a parent agent delegates work, a model is selected or changed, automatic routing/fallback is considered, or runtime model use must be verified.

## 1. Default rule

A delegated agent **SHOULD** use the same primary model identity as the parent session. Compare stable model ID first; if unavailable, compare provider, model name, and version. A shared model family name alone is not sufficient.

The rule applies to the delegated agent's primary reasoning model, not incidental internal helper models. Helper processing must not be used to evade routing controls.

## 2. Preflight classification

Before delegation, record one configuration state:

| State | Meaning | Start allowed? |
|---|---|---|
| `PASS` | Parent and child model configuration match | Yes |
| `APPROVED` | Different model or routing policy has valid prior approval | Within approved scope |
| `PENDING` | Identity, inheritance, or approval cannot be confirmed | No |
| `FAIL` | Different or fallback model is unapproved | No |
| `N/A` | No delegated model is used | Not applicable |

Do not infer inheritance merely because a child model setting is omitted.

## 3. Exceptions

Two exception types are permitted:

- **Model exception:** authorizes a specific alternative model identity.
- **Routing exception:** authorizes a defined automatic selection policy and allowed model pool.

Approval must identify task, agent/work unit, model or routing policy, reason, scope, approver, validity period, and applicable platform policy. The agent must not approve its own exception. An organizational allow-list does not by itself prove parent/child identity.

## 4. Changes and fallback

Do not switch to an unapproved model when the selected model is unavailable. Pause the delegated work and request a new decision. Continue only when the model still matches or the new choice is within a valid exception.

If an unapproved runtime change is detected, stop the affected work, preserve state, record evidence, and follow session resume rules.

## 5. Runtime verification

When evidence is available, record one runtime state:

| State | Meaning |
|---|---|
| `VERIFIED` | Runtime use is supported by sufficient evidence and is in scope |
| `MISMATCH` | Runtime use falls outside the configured or approved scope |
| `UNKNOWN` | Runtime identity/routing result cannot be sufficiently verified |
| `N/A` | No delegated execution occurred |

Configuration compliance and runtime verification are distinct. `PASS + UNKNOWN` may be acceptable for ordinary work if runtime verification was not required in advance. A task that requires verified runtime identity cannot complete with `UNKNOWN`.

## 6. Evidence

Retain the parent model setting, child selection mode, configuration state, exception record if any, and—when available—runtime model, provider/version, routing result, and execution log pointer.
