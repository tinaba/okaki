//! Grammar and pinning behaviour for `source_ref` (design §5.4, PR-057).
//! Assertions are on observable behaviour: what parses, what is rejected and
//! under which stable code, the Display round trip, and what `pin_to_immutable`
//! guarantees before a download begins (RT-MOD-001).

use okaki_model_source::{
    pin_to_immutable, HfRevisionResolver, PinnedSourceRef, RevisionError, SourceRef, SourceRefError,
};

const DIGEST: &str = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
const COMMIT: &str = "8f4c2e6a1b9d07f3e5c8a2b4d6f8091a2b3c4d5e";

struct StubResolver<'a> {
    /// revision -> answer; anything else is unresolvable.
    answers: Vec<(&'a str, Result<String, RevisionError>)>,
}

impl HfRevisionResolver for StubResolver<'_> {
    fn resolve_revision(&self, _repo: &str, revision: &str) -> Result<String, RevisionError> {
        self.answers
            .iter()
            .find(|(r, _)| *r == revision)
            .map(|(_, a)| a.clone())
            .unwrap_or_else(|| {
                Err(RevisionError::Unresolvable {
                    repo: "stub".into(),
                    revision: revision.into(),
                })
            })
    }
}

fn resolver_with(revision: &str, answer: Result<String, RevisionError>) -> StubResolver<'_> {
    StubResolver {
        answers: vec![(revision, answer)],
    }
}

#[test]
fn accepted_forms_parse_and_round_trip() {
    let hf_sha = format!("hf:owner/model@{COMMIT}");
    let url_pinned = format!("url:https://example.com/m.gguf?token=1#{DIGEST}");
    let cases: [(&str, SourceRef); 6] = [
        (
            "hf:owner/model@main",
            SourceRef::Hf {
                repo: "owner/model".into(),
                revision: "main".into(),
            },
        ),
        (
            "hf:owner/model@v1.0",
            SourceRef::Hf {
                repo: "owner/model".into(),
                revision: "v1.0".into(),
            },
        ),
        (
            &hf_sha,
            SourceRef::Hf {
                repo: "owner/model".into(),
                revision: COMMIT.into(),
            },
        ),
        (
            &url_pinned,
            SourceRef::Url {
                url: "https://example.com/m.gguf?token=1".into(),
                sha256: DIGEST.into(),
            },
        ),
        (
            "local:C:\\models\\m.gguf",
            SourceRef::Local {
                path: "C:\\models\\m.gguf".into(),
            },
        ),
        (
            "local:./relative.gguf",
            SourceRef::Local {
                path: "./relative.gguf".into(),
            },
        ),
    ];
    for (input, expected) in cases {
        let parsed = SourceRef::parse(input).unwrap_or_else(|e| panic!("{input}: {e}"));
        assert_eq!(parsed, expected);
        assert_eq!(parsed.to_string(), input, "Display must round-trip");
    }
}

#[test]
fn hf_requires_a_revision() {
    // RT-MOD-001: a mutable name without a revision never parses.
    let err = SourceRef::parse("hf:owner/model").unwrap_err();
    assert_eq!(err.code().get(), "OKK-MDL-SRCREF-INVALID");
    assert!(matches!(err, SourceRefError::InvalidHf { .. }));

    let err = SourceRef::parse("hf:owner/model@").unwrap_err();
    assert!(matches!(err, SourceRefError::InvalidHf { .. }));
}

#[test]
fn hf_rejects_malformed_repo_and_revision() {
    for bad in [
        "hf:@main",
        "hf:owner@main",
        "hf:owner//model@main",
        "hf:own er/model@main",
        "hf:owner/model@ma in",
        "hf:owner/model@v#frag",
    ] {
        let err = SourceRef::parse(bad).unwrap_err();
        assert_eq!(err.code().get(), "OKK-MDL-SRCREF-INVALID", "{bad}");
        assert!(matches!(err, SourceRefError::InvalidHf { .. }), "{bad}");
    }
}

#[test]
fn url_requires_https_and_a_canonical_digest_fragment() {
    for bad in [
        // not https
        "url:http://example.com/m.gguf#x",
        // no fragment
        "url:https://example.com/m.gguf",
        // fragment not a SHA-256
        &format!("url:https://example.com/m.gguf#{}", &DIGEST[..63]),
        &format!("url:https://example.com/m.gguf#{}A", &DIGEST[..63]),
        // empty host
        "url:https://#abc",
        // port-only or non-numeric-port host
        &format!("url:https://:443/m.gguf#{}", DIGEST),
        &format!("url:https://example.com:abc/m.gguf#{}", DIGEST),
        // host with characters outside the DNS alphabet
        &format!("url:https://exa_mple.com/m.gguf#{}", DIGEST),
        // whitespace inside
        "url:https://example.com/ m.gguf",
    ] {
        let err = SourceRef::parse(bad).unwrap_err();
        assert_eq!(err.code().get(), "OKK-MDL-SRCREF-INVALID", "{bad}");
        assert!(matches!(err, SourceRefError::InvalidUrl { .. }), "{bad}");
    }
}

#[test]
fn url_accepts_bracketed_ipv6_hosts_and_round_trips() {
    // RFC 3986 §3.2.2: IPv6 literals sit in brackets; only an optional
    // numeric port may follow the closing bracket.
    for good in [
        // no port
        &format!("url:https://[2001:db8::1]/m.gguf#{DIGEST}"),
        // with port
        &format!("url:https://[2001:db8::1]:8443/m.gguf#{DIGEST}"),
        // loopback and all-zeros compression forms
        &format!("url:https://[::1]/m.gguf#{DIGEST}"),
        &format!("url:https://[::]:443/m.gguf#{DIGEST}"),
        // full eight-group form
        &format!("url:https://[2001:0db8:85a3:0000:0000:8a2e:0370:7334]/m.gguf#{DIGEST}"),
        // dotted-quad IPv4 tail in the final position
        &format!("url:https://[::ffff:203.0.113.195]/m.gguf#{DIGEST}"),
    ] {
        let parsed =
            SourceRef::parse(good).unwrap_or_else(|e| panic!("{good} must parse, got {e}"));
        assert_eq!(parsed.to_string(), *good, "round-trip for {good}");
    }
}

#[test]
fn url_rejects_malformed_ipv6_authorities() {
    for bad in [
        // unbalanced brackets
        &format!("url:https://[2001:db8::1/m.gguf#{DIGEST}"),
        &format!("url:https://2001:db8::1]/m.gguf#{DIGEST}"),
        // colon-split DNS path would mangle this: bare address, no brackets
        &format!("url:https://2001:db8::1/m.gguf#{DIGEST}"),
        // empty brackets
        &format!("url:https://[]/m.gguf#{DIGEST}"),
        // zone index
        &format!("url:https://[fe80::1%eth0]/m.gguf#{DIGEST}"),
        // non-numeric port after the bracket
        &format!("url:https://[::1]:https/m.gguf#{DIGEST}"),
        // empty port after the bracket
        &format!("url:https://[::1]:/m.gguf#{DIGEST}"),
        // trailing characters after the closing bracket
        &format!("url:https://[::1]x/m.gguf#{DIGEST}"),
        // second `::` compression
        &format!("url:https://[1::2::3]/m.gguf#{DIGEST}"),
        // too many groups without compression
        &format!("url:https://[1:2:3:4:5:6:7:8:9]/m.gguf#{DIGEST}"),
        // overlong group
        &format!("url:https://[12345::1]/m.gguf#{DIGEST}"),
        // bare IPv4 is not an IPv6 literal
        &format!("url:https://[203.0.113.195]/m.gguf#{DIGEST}"),
        // non-hex characters
        &format!("url:https://[gggg::1]/m.gguf#{DIGEST}"),
    ] {
        let err = SourceRef::parse(bad).unwrap_err();
        assert_eq!(err.code().get(), "OKK-MDL-SRCREF-INVALID", "{bad}");
        assert!(matches!(err, SourceRefError::InvalidUrl { .. }), "{bad}");
    }
}

#[test]
fn local_requires_a_path_and_defers_root_containment() {
    let err = SourceRef::parse("local:").unwrap_err();
    assert!(matches!(err, SourceRefError::InvalidLocal { .. }));
    // Root containment is the ingest path's okaki-paths gate (SEC-007);
    // the grammar accepts any non-empty path, including traversals, so the
    // containment decision stays in exactly one place.
    assert!(SourceRef::parse("local:../../etc/passwd").is_ok());
}

#[test]
fn unknown_scheme_is_rejected() {
    for bad in [
        "",
        "s3://bucket/m.gguf",
        "hf",
        "hfd:owner/model@main",
        "LOCAL:x",
    ] {
        let err = SourceRef::parse(bad).unwrap_err();
        assert!(matches!(err, SourceRefError::UnknownScheme { .. }), "{bad}");
    }
}

#[test]
fn pinning_resolves_a_mutable_revision_to_a_commit_sha() {
    let reference = SourceRef::parse("hf:owner/model@main").unwrap();
    assert!(!reference.revision_is_immutable());
    let pinned = pin_to_immutable(&reference, &resolver_with("main", Ok(COMMIT.into())))
        .expect("resolvable");
    assert_eq!(
        pinned,
        PinnedSourceRef::Hf {
            repo: "owner/model".into(),
            commit_sha: COMMIT.into()
        }
    );
}

#[test]
fn pinning_skips_the_resolver_for_a_commit_sha_revision() {
    let reference = SourceRef::parse(&format!("hf:owner/model@{COMMIT}")).unwrap();
    assert!(reference.revision_is_immutable());
    // A resolver that would fail is never consulted.
    let pinned = pin_to_immutable(
        &reference,
        &resolver_with(
            "main",
            Err(RevisionError::Unresolvable {
                repo: "owner/model".into(),
                revision: "main".into(),
            }),
        ),
    )
    .expect("already immutable");
    assert_eq!(
        pinned,
        PinnedSourceRef::Hf {
            repo: "owner/model".into(),
            commit_sha: COMMIT.into()
        }
    );
}

#[test]
fn pinning_fails_closed_on_an_unresolvable_revision() {
    let reference = SourceRef::parse("hf:owner/model@some-tag").unwrap();
    let err = pin_to_immutable(&reference, &resolver_with("main", Ok(COMMIT.into())))
        .expect_err("unknown tag must not pin");
    assert_eq!(err.source.code().get(), "OKK-MDL-REVISION-UNRESOLVED");
    assert_eq!(err.repo, "owner/model");
    assert_eq!(err.revision, "some-tag");
}

#[test]
fn pinning_fails_closed_on_a_malformed_resolver_answer() {
    // A resolver answering with a branch name instead of a SHA is a defect,
    // not a pin: the mutable name must not smuggle through.
    let reference = SourceRef::parse("hf:owner/model@main").unwrap();
    let err = pin_to_immutable(&reference, &resolver_with("main", Ok("main".into())))
        .expect_err("non-SHA answer must not pin");
    assert_eq!(err.source.code().get(), "OKK-MDL-REVISION-UNRESOLVED");
    assert!(matches!(
        err.source,
        RevisionError::MalformedResponse { .. }
    ));
}

#[test]
fn url_and_local_pin_without_a_resolver_call() {
    let url = SourceRef::parse(&format!("url:https://example.com/m.gguf#{DIGEST}")).unwrap();
    assert!(url.revision_is_immutable());
    assert_eq!(
        pin_to_immutable(&url, &StubResolver { answers: vec![] }).unwrap(),
        PinnedSourceRef::Url {
            url: "https://example.com/m.gguf".into(),
            sha256: DIGEST.into()
        }
    );
    let local = SourceRef::parse("local:C:\\models\\m.gguf").unwrap();
    assert_eq!(
        pin_to_immutable(&local, &StubResolver { answers: vec![] }).unwrap(),
        PinnedSourceRef::Local {
            path: "C:\\models\\m.gguf".into()
        }
    );
}
