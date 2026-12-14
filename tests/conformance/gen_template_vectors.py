#!/usr/bin/env python3
"""Generate the `template` conformance-vector corpus (issue #105, PR-023b-2).

Every template here is written from the okaki Jinja subset specification
(schema/templates/jinja-subset.yaml, docs/references/jinja-spec.md) and pins
the engine's fail-closed behaviour on unsupported statements/expressions/
filters/names, on malformed templates, and on the parse ceilings — plus
byte-exact render results for the supported surface. No template, code, or
fixture is taken from any upstream implementation (A-5, R-4).

Tokenizer BPE-merge and pre-tokenizer behaviour is deliberately absent: that
format is an unresolved design decision (OD-10, issue #157), so nothing is
guessed here.

Run from anywhere:

    python tests/conformance/gen_template_vectors.py

The output file is generated: edit this script, not vectors/template.yaml.
"""
from __future__ import annotations

import os

import yaml

UNSUPPORTED = "OKK-TPL-UNSUPPORTED"
LIMIT = "OKK-TPL-LIMIT"
MALFORMED = "OKK-TPL-MALFORMED"

# Context used by most render vectors: the closed set of context variables the
# subset defines, with two chat turns and two tool entries.
CONTEXT = {
    "messages": [
        {"role": "user", "content": "hi"},
        {"role": "assistant", "content": "Hello"},
    ],
    "tools": ["a", "b"],
    "add_generation_prompt": False,
    "bos_token": "<s>",
    "eos_token": "</s>",
    "unk_token": "<unk>",
}

# Ceiling constructions follow engine/core/include/okaki/chat_template.h:
# nesting depth 16, 4096 statements, 16384 AST nodes.


def nested_ifs(depth: int) -> str:
    return "{% if messages %}" * depth + "x" + "{% endif %}" * depth


def statements_of(n: int) -> str:
    # Alternating text and output statements: 2*n statements total.
    return "x{{ messages }}" * n


def list_literal(n: int) -> str:
    return "{{ [" + ", ".join("1" for _ in range(n)) + "] }}"


def build_vectors() -> list[dict]:
    vectors: list[dict] = []

    def add(
        vid: str,
        description: str,
        template: str,
        ok: bool,
        code: str | None = None,
        context: dict | None = None,
        output: str | None = None,
    ) -> None:
        entry: dict = {
            "id": vid,
            "description": description,
            "input": {"template": template},
            "expect": {"ok": ok},
        }
        if context is not None:
            entry["input"]["context"] = context
        if not ok:
            entry["expect"]["code"] = code
        elif output is not None:
            entry["expect"]["output"] = output
        vectors.append(entry)

    # ---- Supported surface: one clean parse. ----
    add(
        "tpl-parse-minimal-clean",
        "Plain text with a comment and a supported expression: the smallest "
        "template inside the subset parses clean.",
        "Hello{# note #} {{ messages }}",
        True,
    )

    # ---- Unsupported statements (closed list, jinja-subset.yaml §unsupported). ----
    unsupported_statements = [
        ("macro", "{% macro m(x) %}x{% endmacro %}", "macro definitions"),
        ("set", "{% set x = 1 %}", "variable assignment"),
        ("raw", "{% raw %}{{ messages }}{% endraw %}", "raw blocks"),
        ("include", '{% include "other.jinja" %}', "template inclusion"),
        ("extends", '{% extends "base.jinja" %}', "template inheritance"),
        ("block", "{% block content %}x{% endblock %}", "named blocks"),
        (
            "for-recursive",
            "{% for m in messages recursive %}{{ m }}{% endfor %}",
            "recursive loops",
        ),
        ("do", "{% do helper() %}", "do statements"),
        ("break", "{% for m in messages %}{% break %}{% endfor %}", "break"),
    ]
    for label, template, why in unsupported_statements:
        add(
            f"tpl-parse-unsupported-{label}",
            f"A {why} statement is on the subset's unsupported list: the "
            "template is refused whole, never partially rendered.",
            template,
            False,
            UNSUPPORTED,
        )

    # ---- Unsupported expressions and filters. ----
    unsupported_expressions = [
        ("method-call", "{{ messages.append(1) }}", "method calls"),
        (
            "binary-minus",
            "{{ 1 - 2 }}",
            "the subtraction operator (only + is in the subset)",
        ),
        ("slice", "{{ messages[1:2] }}", "slice expressions"),
        (
            "chained-comparison",
            "{{ messages < tools < messages }}",
            "chained comparisons",
        ),
        ("unknown-filter", "{{ messages | sort }}", "filters outside the closed list"),
        (
            "filter-wrong-arity",
            "{{ messages | join }}",
            "join called without its separator argument",
        ),
        (
            "replace-wrong-arity",
            '{{ "abc" | replace("X") }}',
            "replace called without both arguments",
        ),
    ]
    for label, template, why in unsupported_expressions:
        add(
            f"tpl-parse-unsupported-{label}",
            f"{why.capitalize()} is not in the expression subset: refused as "
            "unsupported rather than evaluated some other way.",
            template,
            False,
            UNSUPPORTED,
        )

    # ---- Unsupported names (closed context list). ----
    unsupported_names = [
        ("undeclared", "{{ foo }}", "a name outside the closed context"),
        ("loop-index", "{% for m in messages %}{{ loop.index }}{% endfor %}", "the loop object"),
        ("range-builtin", "{{ range(3) }}", "builtins such as range()"),
        ("out-of-scope", "{% for m in messages %}{% endfor %}{{ m }}",
         "a loop variable after its loop has closed"),
    ]
    for label, template, why in unsupported_names:
        add(
            f"tpl-parse-unsupported-name-{label}",
            f"{why.capitalize()} is not a context variable: the subset's "
            "closed name list refuses it instead of yielding undefined.",
            template,
            False,
            UNSUPPORTED,
        )

    # ---- Structural refusals the subset maps to UNSUPPORTED: the shape is
    # understood but the construct is not in the subset. ----
    add(
        "tpl-parse-bad-dict-key",
        "A dict literal keyed by a number: dict keys must be bare identifier "
        "names, so a non-identifier key is refused as unsupported.",
        '{{ {1: "user"} }}',
        False,
        UNSUPPORTED,
    )
    add(
        "tpl-parse-bad-for-target",
        "A tuple destructuring for-target: the loop binds a single name, so "
        "destructuring is refused as unsupported.",
        "{% for a, b in messages %}{% endfor %}",
        False,
        UNSUPPORTED,
    )

    # ---- Bad string escape: unsupported, not malformed. ----
    add(
        "tpl-parse-bad-string-escape",
        "A template literal with an escape outside the supported set "
        "(\\\\ \\' \\\" \\n \\r \\t): the subset refuses the escape rather "
        "than passing it through or guessing.",
        '{{ "bad\\qescape" }}',
        False,
        UNSUPPORTED,
    )

    # ---- Malformed templates. ----
    malformed = [
        ("empty-expression", "{{ }}", "an empty expression"),
        ("bad-number", "{{ 1. }}", "a number literal with a trailing dot"),
        ("int-overflow", "{{ 99999999999999999999999 }}",
         "an integer literal too large to represent"),
        ("unterminated-statement-tag", "{%", "a statement tag that never closes"),
        ("unterminated-string", '{{ "abc }}', "a string literal that never closes"),
        ("unexpected-endif", "{% endif %}", "an endif with no open block"),
        ("unbalanced-if", "{% if messages %}x", "a block left open at end of input"),
    ]
    for label, template, why in malformed:
        add(
            f"tpl-parse-malformed-{label}",
            f"{why.capitalize()} makes the template unparseable: refused as "
            "malformed, not repaired.",
            template,
            False,
            MALFORMED,
        )

    # ---- Ceilings: one below (accepted) and one above (LIMIT) each. ----
    add(
        "tpl-parse-depth-at-ceiling",
        "16 nested if blocks, exactly at the depth ceiling of 16: the last "
        "accepted nesting level, pinning the boundary from below.",
        nested_ifs(16),
        True,
    )
    add(
        "tpl-parse-depth-over-ceiling",
        "17 nested if blocks, one past the depth ceiling of 16: depth is "
        "bounded so pathological nesting cannot exhaust the parser's stack.",
        nested_ifs(17),
        False,
        LIMIT,
    )
    add(
        "tpl-parse-subscript-depth-over-ceiling",
        "40 chained subscript expressions, past the expression depth ceiling: "
        "the bound applies inside a single expression too.",
        "{{ " + "messages[" * 40 + "]" * 40 + " }}",
        False,
        LIMIT,
    )
    add(
        "tpl-parse-statements-at-ceiling",
        "2048 text/output statement pairs: exactly 4096 statements, the "
        "ceiling, accepted.",
        statements_of(2048),
        True,
    )
    add(
        "tpl-parse-statements-over-ceiling",
        "2049 text/output statement pairs (4098 statements): one past the "
        "4096-statement ceiling, refused as a limit rather than parsed.",
        statements_of(2049),
        False,
        LIMIT,
    )
    add(
        "tpl-parse-nodes-at-ceiling",
        "A list literal of 16383 elements plus its list node: exactly "
        "16384 AST nodes, the ceiling, accepted.",
        list_literal(16383),
        True,
    )
    add(
        "tpl-parse-nodes-over-ceiling",
        "A list literal of 16384 elements plus its list node (16385 nodes): "
        "one past the node ceiling, refused as a limit.",
        list_literal(16384),
        False,
        LIMIT,
    )

    # ---- Render results: byte-exact output for the supported surface. ----
    add(
        "tpl-render-subscript-mapping",
        "Subscript plus attribute access on a message mapping renders the "
        "content byte-for-byte.",
        "{{ messages[0].content }}",
        True,
        context=CONTEXT,
        output="hi",
    )
    add(
        "tpl-render-attribute-all",
        "Attribute access on every message in a loop renders roles and "
        "contents in source order.",
        "{% for m in messages %}[{{ m.role }}]{{ m.content }}{% endfor %}",
        True,
        context=CONTEXT,
        output="[user]hi[assistant]Hello",
    )
    add(
        "tpl-render-if-false",
        "An if/else over the add_generation_prompt boolean takes the else "
        "branch when the flag is false.",
        "{% if add_generation_prompt %}assistant:{% else %}none:{% endif %}",
        True,
        context=CONTEXT,
        output="none:",
    )
    add(
        "tpl-render-if-true",
        "The same if/else takes the if branch when the flag is true.",
        "{% if add_generation_prompt %}assistant:{% else %}none:{% endif %}",
        True,
        context={**CONTEXT, "add_generation_prompt": True},
        output="assistant:",
    )
    add(
        "tpl-render-whitespace-control",
        "Strip markers on an output tag trim the surrounding whitespace runs, "
        "leaving only the concatenated words.",
        "pre   {{- messages[0].content -}}   post",
        True,
        context=CONTEXT,
        output="prehipost",
    )
    add(
        "tpl-render-scalar-literals",
        "Number, boolean, and null literals render with their pinned textual "
        "forms (integers decimal, floats shortest round-trip, true/false, "
        "null as the empty string).",
        "{{ 42 }}|{{ 1.5 }}|{{ true }}|{{ null }}",
        True,
        context={},
        output="42|1.5|true|",
    )
    add(
        "tpl-render-filter-chain",
        "Filters compose left to right: trim then upper.",
        '{{ "  hi  " | trim | upper }}',
        True,
        context={},
        output="HI",
    )
    add(
        "tpl-render-length",
        "The length filter counts the messages list.",
        "{{ messages | length }}",
        True,
        context=CONTEXT,
        output="2",
    )
    add(
        "tpl-render-join",
        "The join filter joins the tools list with the separator argument.",
        '{{ tools | join(", ") }}',
        True,
        context=CONTEXT,
        output="a, b",
    )
    add(
        "tpl-render-int-float",
        "The int and float filters convert strings to their pinned numeric "
        "renderings.",
        '{{ "42" | int }}|{{ "1.5" | float }}',
        True,
        context={},
        output="42|1.5",
    )
    add(
        "tpl-render-first-last",
        "The first and last filters pick the list ends.",
        "{{ tools | first }}{{ tools | last }}",
        True,
        context=CONTEXT,
        output="ab",
    )
    add(
        "tpl-render-replace",
        "The replace filter substitutes every occurrence of the old "
        "substring.",
        '{{ "aXbXa" | replace("X", "-") }}',
        True,
        context={},
        output="a-b-a",
    )
    add(
        "tpl-render-tojson-mapping",
        "tojson on a mapping renders compact JSON with insertion-ordered "
        "keys and no insignificant whitespace.",
        '{{ {"role": messages[0].role} | tojson }}',
        True,
        context=CONTEXT,
        output='{"role":"user"}',
    )
    add(
        "tpl-render-tojson-unicode",
        "tojson escapes non-ASCII context values as lowercase \\uXXXX "
        "sequences, so a value carrying é and 日 renders deterministically.",
        "{{ bos_token | tojson }}",
        True,
        context={**CONTEXT, "bos_token": "é日"},
        output='"\\u00e9\\u65e5"',
    )

    # ---- Render refusals: the context contract fails closed. ----
    add(
        "tpl-render-unknown-name",
        "The template names unk_token but the context omits it: a name "
        "absent from the context is refused, never rendered as undefined.",
        "{{ unk_token }}",
        False,
        UNSUPPORTED,
        context={k: v for k, v in CONTEXT.items() if k != "unk_token"},
    )
    add(
        "tpl-render-missing-key",
        "messages[0] has no name key: a missing mapping key is refused "
        "rather than rendered as an empty or placeholder value.",
        "{{ messages[0].name }}",
        False,
        UNSUPPORTED,
        context=CONTEXT,
    )
    add(
        "tpl-render-not-iterable",
        "A for loop over the add_generation_prompt boolean: only lists are "
        "iterable, so the template is refused instead of looping zero or one "
        "times.",
        "{% for c in add_generation_prompt %}{% endfor %}",
        False,
        UNSUPPORTED,
        context=CONTEXT,
    )
    add(
        "tpl-render-shadowed-name",
        "A loop variable shadows the declared name messages: shadowing is "
        "refused so the template cannot rebind a context variable.",
        "{% for messages in tools %}{{ messages }}{% endfor %}",
        False,
        UNSUPPORTED,
        context=CONTEXT,
    )
    add(
        "tpl-render-list-scalar",
        "Emitting the messages list directly as text: lists have no scalar "
        "form in the subset, so the render is refused as malformed.",
        "{{ messages }}",
        False,
        MALFORMED,
        context=CONTEXT,
    )
    add(
        "tpl-render-arithmetic-type-mismatch",
        "Adding two integers: the subset has no arithmetic on scalars, and "
        "the type error surfaces as a malformed render.",
        "{{ 1 + 2 }}",
        False,
        MALFORMED,
        context={},
    )

    return vectors


def main() -> None:
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    document = {
        "schema_version": 1,
        "suite": "template",
        "provenance": {
            "source": "okaki-generated from schema/templates/jinja-subset.yaml; "
            "no upstream template, code, or fixture is reused",
            "licence": "MIT",
            "reference_record": "jinja-spec",
        },
        "vectors": build_vectors(),
    }
    body = yaml.safe_dump(
        document,
        sort_keys=False,
        allow_unicode=True,
        width=10**6,
        default_flow_style=False,
    )
    out_path = os.path.join(root, "tests", "conformance", "vectors", "template.yaml")
    header_comment = (
        "# Generated by tests/conformance/gen_template_vectors.py — do not edit.\n"
        "# Regenerate with: python tests/conformance/gen_template_vectors.py\n"
        "# Vectors are specification-derived (schema/templates/jinja-subset.yaml,\n"
        "# docs/references/jinja-spec.md); see docs/references/conformance-vectors.md (A-5).\n"
    )
    with open(out_path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(header_comment + body)
    print(f"wrote {out_path} ({len(document['vectors'])} vectors)")


if __name__ == "__main__":
    main()