// runbook-gate: exempt
use okaki_observability::*;

#[test]
fn per_core_counter_flush_resets() {
    let c = PerCoreCounter::new(4);
    for _ in 0..100 {
        c.inc();
    }
    assert!(c.slot_count() >= 1);
    assert_eq!(c.peek(), 100);
    assert_eq!(c.flush(), 100);
    assert_eq!(c.peek(), 0);
}

#[test]
fn histogram_buckets_and_sum() {
    let h = Histogram::new(TTFT_BUCKETS);
    h.observe(0.05);
    h.observe(0.5);
    h.observe(12.0);
    assert_eq!(h.count_le(3), 1); // <=0.05
    assert_eq!(h.count_le(6), 2); // <=0.5
    assert_eq!(h.total(), 3);
    assert!((h.sum() - 12.55).abs() < 1e-9);
}

#[test]
fn monitoring_overhead_within_3pct() {
    let overhead = measure_overhead(20_000);
    assert!(
        overhead <= 0.03,
        "per-core atomic overhead {overhead} exceeds NFR-P-006 3%"
    );
}

#[test]
fn snapshot_cache_fresh_and_last_known_good() {
    let cache = SnapshotCache::default();
    let snap = EngineSnapshot {
        gpu_util_pct: 42.0,
        captured_at_ms: 1000,
        ..Default::default()
    };
    cache.put(snap.clone());
    assert!(cache.get_fresh(1500, 1000).is_some());
    assert!(cache.get_fresh(5000, 1000).is_none());
    let (got, age) = cache.last_known_good(5000).unwrap();
    assert_eq!(got, snap);
    assert_eq!(age, 4000);
}

#[test]
fn registry_exposition_covers_obs001_with_alias_and_revision() {
    let m = MetricsRegistry::default();
    m.requests_total.inc_by(7);
    m.record_error("OKK-ENG-0001");
    m.record_error("OKK-ENG-0001");
    m.decode_tokens.inc_by(42);
    m.queue_depth.store(3, std::sync::atomic::Ordering::Relaxed);
    m.active_slots
        .store(2, std::sync::atomic::Ordering::Relaxed);
    m.worker_restarts.inc();
    m.worker_quarantines.inc();
    m.set_model_state("chat", "rev-2026-12-26", 2);
    m.vram_bytes
        .store(1_000_000, std::sync::atomic::Ordering::Relaxed);
    m.ttft.observe(0.1);
    m.inter_token.observe(0.02);
    m.queue_wait.observe(0.05);
    m.batch_size.observe(8.0);
    let text = m.render();
    for needle in [
        "okaki_requests_total",
        "okaki_request_errors_by_code_total",
        "okaki_decode_tokens_total",
        "okaki_queue_depth",
        "okaki_active_slots",
        "okaki_worker_restarts_total",
        "okaki_worker_quarantines_total",
        "okaki_ttft_seconds_bucket",
        "okaki_inter_token_seconds_bucket",
        "okaki_queue_wait_seconds_bucket",
        "okaki_batch_size_bucket",
        "okaki_vram_bytes",
        "okaki_ram_bytes",
        "okaki_gpu_utilization",
        "okaki_gpu_temperature_celsius",
        "okaki_gpu_power_watts",
        "model_alias=\"chat\"",
        "model_revision=\"rev-2026-12-26\"",
    ] {
        assert!(text.contains(needle), "missing {needle} in:\n{text}");
    }
    let totals = m.flush();
    assert_eq!(totals.requests, 7);
    assert_eq!(totals.errors, 2);
    assert_eq!(m.requests_total.peek(), 0);
}

#[test]
fn redaction_and_rescan() {
    let (clean, _) =
        redact_until_clean(r#"{"api_key": "sk-secret123", "token": "abc", "name": "ok"}"#);
    eprintln!("CLEAN={clean}");
    assert!(scan_secrets(&clean).is_empty(), "leak in {clean}");
    assert!(!clean.contains("sk-secret123"));
    let leaks = fixture_secret_leaks(r#"Bearer xyz789 api_key=secretvalue sk-abcdef"#);
    eprintln!("LEAKS={leaks:?}");
    assert_eq!(leaks.len(), 3);
}

fn sample_input(engine_alive: bool, now_ms: u64) -> BundleInput {
    let cache = SnapshotCache::default();
    cache.put(EngineSnapshot {
        gpu_util_pct: 55.0,
        gpu_temp_c: 61.0,
        captured_at_ms: 1000,
        ..Default::default()
    });
    BundleInput {
        versions: "okakid 0.0.0".into(),
        compatibility_decision: "PASS".into(),
        compatibility_matrix_revision: "rev-7".into(),
        hardware_fingerprint: "sha256:abc".into(),
        routes: vec!["decode:cuda".into()],
        runtime_profile: "RT-QI-1".into(),
        fallbacks: vec!["hybrid".into()],
        config_text: r#"bind = "127.0.0.1:8443" api_key = "sk-live-secret""#.into(),
        recent_errors: vec!["OKK-ENG-0001 engine hiccup".into()],
        metrics_window: "okaki_requests_total 3".into(),
        certification: "experimental".into(),
        advisories: vec!["AD-1: model staged".into()],
        loaded_modules: vec![ModuleInfo {
            path: "okakid.exe".into(),
            build_id_or_pdb: "guid-1".into(),
        }],
        wer_data: vec!["bucket-42 faulting module okakid.exe".into()],
        snapshot: None,
        engine_alive,
        snapshot_cache: cache,
        now_ms,
        ..Default::default()
    }
}

#[test]
fn bundle_dead_engine_uses_fresh_stamped_last_known_good() {
    let bundle = build_bundle(&sample_input(false, 2500));
    assert!(bundle.used_last_known_good);
    assert_eq!(bundle.freshness_ms, Some(1500));
    assert!(bundle.json.contains("last-known-good"));
    assert!(bundle.json.contains("snapshot_freshness_ms"));
    assert!(bundle.json.contains("advisories"));
    assert!(bundle.json.contains("okakid.exe"));
    assert!(bundle.json.contains("bucket-42"));
    assert!(!bundle.json.contains("sk-live-secret"));
    assert!(
        scan_secrets(&bundle.json).is_empty(),
        "unredacted secret in bundle"
    );
    assert!(bundle.entries.iter().any(|(n, _)| n == "advisories.json"));
}

#[test]
fn bundle_oversized_section_aborts_to_minimal() {
    let mut input = sample_input(true, 1000);
    input.config_text = "x".repeat(70_000);
    input.max_section_bytes = 65_536;
    let bundle = build_bundle(&input);
    assert!(bundle.truncated);
    assert!(bundle.json.contains("minimal"));
    assert!(bundle.json.contains("config"));
}

#[test]
fn audit_query_filters_and_chain() {
    let entries = vec![
        AuditEntry {
            seq: 1,
            ts: 100,
            actor: "local-user:sid1".into(),
            operation: "load".into(),
            target: "model-a".into(),
            result: "ok".into(),
            correlation_id: "c1".into(),
            payload_digest: "d1".into(),
            prev_hash: "".into(),
            entry_hash: "h1".into(),
        },
        AuditEntry {
            seq: 2,
            ts: 200,
            actor: "api:127.0.0.1".into(),
            operation: "unload".into(),
            target: "model-a".into(),
            result: "ok".into(),
            correlation_id: "c2".into(),
            payload_digest: "d2".into(),
            prev_hash: "h1".into(),
            entry_hash: "h2".into(),
        },
    ];
    assert!(verify_audit_chain(&entries));
    let q = AuditQuery {
        actor: Some("api:127.0.0.1".into()),
        since_ms: Some(150),
        ..Default::default()
    };
    let hits = query_audit(&entries, &q);
    assert_eq!(hits.len(), 1);
    assert_eq!(hits[0].seq, 2);
    let q2 = AuditQuery {
        limit: Some(1),
        offset: 1,
        ..Default::default()
    };
    assert_eq!(query_audit(&entries, &q2).len(), 1);
    assert_eq!(query_audit(&entries, &AuditQuery::default()).len(), 2);
}

#[test]
fn percentile_nearest_rank() {
    let samples = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0];
    assert_eq!(percentile(&samples, 50.0), 5.0);
    assert_eq!(percentile(&samples, 90.0), 9.0);
    assert_eq!(percentile(&samples, 100.0), 10.0);
    assert_eq!(percentile(&[3.0, 1.0, 2.0], 50.0), 2.0);
}

#[test]
fn runner_guards_invalidate() {
    let good = RunnerEnv::default();
    assert!(env_is_valid(&good, 10.0));
    let mut hot = good.clone();
    hot.thermal_throttled = true;
    assert!(guard_violations(&hot, 10.0)
        .iter()
        .any(|r| r.contains("thermal")));
    let mut bat = good.clone();
    bat.on_ac_power = false;
    bat.background_load_pct = 25.0;
    assert_eq!(guard_violations(&bat, 10.0).len(), 2);
}

#[test]
fn perf_run_raw_json_preserves_samples_and_percentiles() {
    let run = PerfRun {
        run_id: "run-1".into(),
        metric: "decode_tps".into(),
        samples: vec![10.0, 20.0, 30.0, 40.0],
        env: RunnerEnv::default(),
        max_background_pct: 10.0,
    };
    let parsed: serde_json::Value = serde_json::from_str(&run.to_raw_json()).unwrap();
    assert_eq!(
        parsed["samples"],
        serde_json::json!([10.0, 20.0, 30.0, 40.0])
    );
    assert_eq!(parsed["percentiles"]["p50"], serde_json::json!(20.0));
    assert_eq!(
        parsed["percentile_method"],
        serde_json::json!("nearest-rank")
    );
    assert_eq!(parsed["valid"], serde_json::json!(true));
}
