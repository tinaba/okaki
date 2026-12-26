//! M12 Observability (PR-078..PR-081; OBS-001/002/004/005, SEC-005/008, NFR-P-006, design 11).

use std::collections::BTreeMap;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, RwLock};
use std::time::{SystemTime, UNIX_EPOCH};

fn num_cores() -> usize {
    std::thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(4)
        .max(1)
}

pub fn now_unix_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

/// Per-core counter: hot path is a single atomic add (no lock, no allocation).
pub struct PerCoreCounter {
    cells: Vec<AtomicU64>,
    next: AtomicU64,
}

impl PerCoreCounter {
    pub fn new(n: usize) -> Self {
        let n = n.max(1);
        Self {
            cells: (0..n).map(|_| AtomicU64::new(0)).collect(),
            next: AtomicU64::new(0),
        }
    }
    #[inline]
    pub fn inc(&self) {
        let i = self.next.fetch_add(1, Ordering::Relaxed) as usize % self.cells.len();
        self.cells[i].fetch_add(1, Ordering::Relaxed);
    }
    pub fn inc_by(&self, n: u64) {
        for _ in 0..n {
            self.inc();
        }
    }
    pub fn slot_count(&self) -> usize {
        self.cells.len()
    }
    /// Sum without resetting.
    pub fn peek(&self) -> u64 {
        self.cells.iter().map(|c| c.load(Ordering::Relaxed)).sum()
    }
    /// Swap every slot to zero and sum: the async-flush primitive.
    pub fn flush(&self) -> u64 {
        self.cells
            .iter()
            .map(|c| c.swap(0, Ordering::Relaxed))
            .sum()
    }
}

/// Cumulative-bucket histogram with per-core buckets and a CAS-accumulated sum.
pub struct Histogram {
    bounds: Vec<f64>,
    buckets: Vec<PerCoreCounter>,
    total: AtomicU64,
    sum: AtomicU64,
}

impl Histogram {
    pub fn new(bounds: &[f64]) -> Self {
        Self {
            bounds: bounds.to_vec(),
            buckets: bounds
                .iter()
                .map(|_| PerCoreCounter::new(num_cores()))
                .collect(),
            total: AtomicU64::new(0),
            sum: AtomicU64::new(0),
        }
    }
    pub fn observe(&self, v: f64) {
        self.total.fetch_add(1, Ordering::Relaxed);
        for (i, b) in self.bounds.iter().enumerate() {
            if v <= *b {
                self.buckets[i].inc();
            }
        }
        let mut cur = self.sum.load(Ordering::Relaxed);
        loop {
            match self.sum.compare_exchange_weak(
                cur,
                (f64::from_bits(cur) + v).to_bits(),
                Ordering::Relaxed,
                Ordering::Relaxed,
            ) {
                Ok(_) => break,
                Err(actual) => cur = actual,
            }
        }
    }
    pub fn count_le(&self, idx: usize) -> u64 {
        self.buckets.get(idx).map(|b| b.peek()).unwrap_or(0)
    }
    pub fn total(&self) -> u64 {
        self.total.load(Ordering::Relaxed)
    }
    pub fn sum(&self) -> f64 {
        f64::from_bits(self.sum.load(Ordering::Relaxed))
    }
    pub fn bounds(&self) -> &[f64] {
        &self.bounds
    }
    pub fn flush_buckets(&self) -> Vec<u64> {
        self.buckets.iter().map(|b| b.flush()).collect()
    }
}

pub const TTFT_BUCKETS: &[f64] = &[
    0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.5, 5.0, 10.0,
];
pub const INTER_TOKEN_BUCKETS: &[f64] = &[0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.28];
pub const QUEUE_WAIT_BUCKETS: &[f64] = &[0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0, 2.5, 5.0];
pub const BATCH_BUCKETS: &[f64] = &[1.0, 2.0, 4.0, 8.0, 16.0, 32.0, 64.0];

#[derive(Clone, Debug, Default, PartialEq)]
pub struct EngineSnapshot {
    pub gpu_util_pct: f64,
    pub gpu_temp_c: f64,
    pub gpu_power_watts: f64,
    pub vram_bytes: u64,
    pub ram_bytes: u64,
    pub captured_at_ms: u64,
    pub active_model_alias: Option<String>,
    pub active_model_revision: Option<String>,
    pub ready: bool,
}

#[derive(Default)]
pub struct SnapshotCache {
    inner: Mutex<Option<EngineSnapshot>>,
}

impl Clone for SnapshotCache {
    fn clone(&self) -> Self {
        Self {
            inner: Mutex::new(self.inner.lock().unwrap().clone()),
        }
    }
}

impl SnapshotCache {
    pub fn new() -> Self {
        Self::default()
    }
    pub fn put(&self, snap: EngineSnapshot) {
        *self.inner.lock().unwrap() = Some(snap);
    }
    pub fn get_fresh(&self, now_ms: u64, max_age_ms: u64) -> Option<EngineSnapshot> {
        let g = self.inner.lock().unwrap();
        let s = g.as_ref()?;
        if now_ms.saturating_sub(s.captured_at_ms) <= max_age_ms {
            Some(s.clone())
        } else {
            None
        }
    }
    pub fn last_known_good(&self, now_ms: u64) -> Option<(EngineSnapshot, u64)> {
        let g = self.inner.lock().unwrap();
        let s = g.as_ref()?;
        Some((s.clone(), now_ms.saturating_sub(s.captured_at_ms)))
    }
}

pub const MODEL_STATE_UNLOADED: u64 = 0;
pub const MODEL_STATE_LOADED: u64 = 1;
pub const MODEL_STATE_ACTIVE: u64 = 2;

#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct FlushTotals {
    pub requests: u64,
    pub errors: u64,
    pub decode_tokens: u64,
    pub queue_depth: u64,
    pub active_slots: u64,
    pub cancellations: u64,
    pub timeouts: u64,
    pub overloads: u64,
    pub worker_restarts: u64,
    pub worker_quarantines: u64,
}

fn esc(s: &str) -> String {
    s.replace('\\', "\\\\")
        .replace('"', "\\\"")
        .replace('\n', "\\n")
}

/// OBS-001 metrics registry (design 11.1). Hot path = per-core atomics only.
pub struct MetricsRegistry {
    pub requests_total: PerCoreCounter,
    pub errors_total: PerCoreCounter,
    pub decode_tokens: PerCoreCounter,
    pub queue_depth: AtomicU64,
    pub active_slots: AtomicU64,
    pub cancellations: PerCoreCounter,
    pub timeouts: PerCoreCounter,
    pub overloads: PerCoreCounter,
    pub worker_restarts: PerCoreCounter,
    pub worker_quarantines: PerCoreCounter,
    pub vram_bytes: AtomicU64,
    pub ram_bytes: AtomicU64,
    pub ttft: Histogram,
    pub inter_token: Histogram,
    pub queue_wait: Histogram,
    pub batch_size: Histogram,
    pub errors_by_code: Mutex<BTreeMap<String, PerCoreCounter>>,
    pub model_state: RwLock<BTreeMap<(String, String), AtomicU64>>,
    pub snapshot_cache: SnapshotCache,
}

impl Default for MetricsRegistry {
    fn default() -> Self {
        Self::new()
    }
}

impl MetricsRegistry {
    pub fn new() -> Self {
        Self {
            requests_total: PerCoreCounter::new(num_cores()),
            errors_total: PerCoreCounter::new(num_cores()),
            decode_tokens: PerCoreCounter::new(num_cores()),
            queue_depth: AtomicU64::new(0),
            active_slots: AtomicU64::new(0),
            cancellations: PerCoreCounter::new(num_cores()),
            timeouts: PerCoreCounter::new(num_cores()),
            overloads: PerCoreCounter::new(num_cores()),
            worker_restarts: PerCoreCounter::new(num_cores()),
            worker_quarantines: PerCoreCounter::new(num_cores()),
            vram_bytes: AtomicU64::new(0),
            ram_bytes: AtomicU64::new(0),
            ttft: Histogram::new(TTFT_BUCKETS),
            inter_token: Histogram::new(INTER_TOKEN_BUCKETS),
            queue_wait: Histogram::new(QUEUE_WAIT_BUCKETS),
            batch_size: Histogram::new(BATCH_BUCKETS),
            errors_by_code: Mutex::new(BTreeMap::new()),
            model_state: RwLock::new(BTreeMap::new()),
            snapshot_cache: SnapshotCache::new(),
        }
    }
    pub fn record_request(&self) {
        self.requests_total.inc();
    }
    pub fn record_error(&self, code: &str) {
        self.errors_total.inc();
        let mut m = self.errors_by_code.lock().unwrap();
        m.entry(code.to_string())
            .or_insert_with(|| PerCoreCounter::new(num_cores()))
            .inc();
    }
    pub fn add_decode_tokens(&self, n: u64) {
        self.decode_tokens.inc_by(n);
    }
    pub fn record_cancellation(&self) {
        self.cancellations.inc();
    }
    pub fn record_timeout(&self) {
        self.timeouts.inc();
    }
    pub fn record_overload(&self) {
        self.overloads.inc();
    }
    pub fn record_worker_restart(&self) {
        self.worker_restarts.inc();
    }
    pub fn record_worker_quarantine(&self) {
        self.worker_quarantines.inc();
    }
    pub fn set_model_state(&self, alias: &str, revision: &str, state: u64) {
        let mut m = self.model_state.write().unwrap();
        let entry = m
            .entry((alias.to_string(), revision.to_string()))
            .or_insert_with(|| AtomicU64::new(0));
        entry.store(state, Ordering::Relaxed);
    }
    /// Async flush: drain all per-core counters and return totals.
    pub fn flush(&self) -> FlushTotals {
        FlushTotals {
            requests: self.requests_total.flush(),
            errors: self.errors_total.flush(),
            decode_tokens: self.decode_tokens.flush(),
            queue_depth: self.queue_depth.load(Ordering::Relaxed),
            active_slots: self.active_slots.load(Ordering::Relaxed),
            cancellations: self.cancellations.flush(),
            timeouts: self.timeouts.flush(),
            overloads: self.overloads.flush(),
            worker_restarts: self.worker_restarts.flush(),
            worker_quarantines: self.worker_quarantines.flush(),
        }
    }
    pub fn render(&self) -> String {
        let now = now_unix_ms();
        let (gpu_util, gpu_temp, gpu_power, _vram, _ram, freshness) =
            match self.snapshot_cache.last_known_good(now) {
                Some((s, age)) => (
                    s.gpu_util_pct,
                    s.gpu_temp_c,
                    s.gpu_power_watts,
                    s.vram_bytes,
                    s.ram_bytes,
                    age,
                ),
                None => (0.0, 0.0, 0.0, 0, 0, 0),
            };
        let mut out = String::new();
        out.push_str(
            "# HELP okaki_requests_total Total requests.\n# TYPE okaki_requests_total counter\n",
        );
        out.push_str(&format!(
            "okaki_requests_total {}\n",
            self.requests_total.peek()
        ));
        out.push_str(
            "# HELP okaki_errors_total Total errors.\n# TYPE okaki_errors_total counter\n",
        );
        out.push_str(&format!(
            "okaki_errors_total {}\n",
            self.errors_total.peek()
        ));
        {
            let m = self.errors_by_code.lock().unwrap();
            for (code, c) in m.iter() {
                out.push_str(&format!(
                    "okaki_request_errors_by_code_total{{code=\"{}\"}} {}\n",
                    esc(code),
                    c.peek()
                ));
            }
        }
        out.push_str("# HELP okaki_decode_tokens_total Decode tokens.\n# TYPE okaki_decode_tokens_total counter\n");
        out.push_str(&format!(
            "okaki_decode_tokens_total {}\n",
            self.decode_tokens.peek()
        ));
        out.push_str(&format!(
            "# HELP okaki_queue_depth Queue depth.\n# TYPE okaki_queue_depth gauge\nokaki_queue_depth {}\n",
            self.queue_depth.load(Ordering::Relaxed)
        ));
        out.push_str(&format!(
            "# HELP okaki_active_slots Active slots.\n# TYPE okaki_active_slots gauge\nokaki_active_slots {}\n",
            self.active_slots.load(Ordering::Relaxed)
        ));
        out.push_str(&format!(
            "# HELP okaki_worker_restarts_total Worker restarts.\n# TYPE okaki_worker_restarts_total counter\nokaki_worker_restarts_total {}\n",
            self.worker_restarts.peek()
        ));
        out.push_str(&format!(
            "# HELP okaki_worker_quarantines_total Worker quarantines.\n# TYPE okaki_worker_quarantines_total counter\nokaki_worker_quarantines_total {}\n",
            self.worker_quarantines.peek()
        ));
        out.push_str(
            "# HELP okaki_gpu_utilization GPU utilization.\n# TYPE okaki_gpu_utilization gauge\n",
        );
        out.push_str(&format!("okaki_gpu_utilization {}\n", gpu_util));
        out.push_str("# HELP okaki_gpu_temperature_celsius GPU temperature.\n# TYPE okaki_gpu_temperature_celsius gauge\n");
        out.push_str(&format!("okaki_gpu_temperature_celsius {}\n", gpu_temp));
        out.push_str(
            "# HELP okaki_gpu_power_watts GPU power.\n# TYPE okaki_gpu_power_watts gauge\n",
        );
        out.push_str(&format!("okaki_gpu_power_watts {}\n", gpu_power));
        out.push_str("# HELP okaki_vram_bytes VRAM used.\n# TYPE okaki_vram_bytes gauge\n");
        out.push_str(&format!(
            "okaki_vram_bytes {}\n",
            self.vram_bytes.load(Ordering::Relaxed)
        ));
        out.push_str("# HELP okaki_ram_bytes RAM used.\n# TYPE okaki_ram_bytes gauge\n");
        out.push_str(&format!(
            "okaki_ram_bytes {}\n",
            self.ram_bytes.load(Ordering::Relaxed)
        ));
        out.push_str("# HELP okaki_snapshot_freshness_ms Age of cached engine snapshot.\n# TYPE okaki_snapshot_freshness_ms gauge\n");
        out.push_str(&format!("okaki_snapshot_freshness_ms {}\n", freshness));
        {
            let m = self.model_state.read().unwrap();
            for ((alias, revision), v) in m.iter() {
                out.push_str(&format!(
                    "okaki_model_state{{model_alias=\"{}\",model_revision=\"{}\"}} {}\n",
                    esc(alias),
                    esc(revision),
                    v.load(Ordering::Relaxed)
                ));
            }
        }
        let hist = |name: &str, h: &Histogram| {
            let mut s = format!("# HELP {name} Histogram.\n# TYPE {name} histogram\n");
            for (i, b) in h.bounds().iter().enumerate() {
                s.push_str(&format!(
                    "{name}_bucket{{le=\"{}\"}} {}\n",
                    b,
                    h.count_le(i)
                ));
            }
            s.push_str(&format!(
                "{name}_sum {}\n{name}_count {}\n",
                h.sum(),
                h.total()
            ));
            s
        };
        out.push_str(&hist("okaki_ttft_seconds", &self.ttft));
        out.push_str(&hist("okaki_inter_token_seconds", &self.inter_token));
        out.push_str(&hist("okaki_queue_wait_seconds", &self.queue_wait));
        out.push_str(&hist("okaki_batch_size", &self.batch_size));
        out
    }
}

/// Measure monitoring overhead: inc_ns per 1000 volatile work units.
/// A work unit is 100 volatile loads/stores through an array, defeating
/// constant folding and hoisting; the ratio inc/work must be <= 3% (NFR-P-006).
pub fn measure_overhead(iterations: usize) -> f64 {
    let counter = PerCoreCounter::new(num_cores());
    let t0 = std::time::Instant::now();
    for _ in 0..iterations {
        counter.inc();
    }
    let inc_ns = t0.elapsed().as_nanos() as f64 / iterations as f64;
    let mut arr: Vec<u64> = (0..4096).map(|i| i as u64).collect();
    let mut plain: usize = 7;
    let t1 = std::time::Instant::now();
    for _ in 0..iterations {
        for _ in 0..1000 {
            unsafe {
                let v = std::ptr::read_volatile(&arr[plain % 4096]);
                plain = (v as usize).wrapping_add(1);
                std::ptr::write_volatile(&mut arr[plain % 4096], plain as u64);
            }
        }
    }
    let work_ns = t1.elapsed().as_nanos() as f64 / iterations as f64;
    let _ = plain;
    inc_ns / work_ns
}

const SECRET_KEYS: &[&str] = &[
    "api_key", "apikey", "apiKey", "token", "secret", "password", "passwd",
];

fn mask_token(tok: &str) -> String {
    if tok.starts_with("sk-") {
        return "****".to_string();
    }
    if tok.len() > 4 {
        format!("{}****", &tok[..4])
    } else {
        "****".to_string()
    }
}

fn is_secret_key_word(word: &str) -> bool {
    SECRET_KEYS.contains(&word)
        || word.eq_ignore_ascii_case("api_key")
        || word.eq_ignore_ascii_case("token")
        || word.eq_ignore_ascii_case("secret")
        || word.eq_ignore_ascii_case("password")
}

fn scan_value_after_sep(s: &str, k: usize) -> Option<(usize, usize)> {
    let b = s.as_bytes();
    let mut v = k + 1;
    while v < b.len() && b[v].is_ascii_whitespace() {
        v += 1;
    }
    if v < b.len() && (b[v] == b'"' || b[v] == b'\'') {
        v += 1;
        while v < b.len() && b[v].is_ascii_whitespace() {
            v += 1;
        }
    }
    let start = v;
    while v < b.len()
        && !matches!(
            b[v],
            b'"' | b'\'' | b',' | b'}' | b']' | b' ' | b'\t' | b'\n' | b'\r'
        )
    {
        v += 1;
    }
    if v > start && !s[start..v].starts_with("****") {
        Some((start, v))
    } else {
        None
    }
}

/// Scan a string for secret material. Returns byte ranges to mask.
pub fn scan_secrets(s: &str) -> Vec<(usize, usize)> {
    let b = s.as_bytes();
    let mut spans: Vec<(usize, usize)> = Vec::new();
    let mut i = 0usize;
    while i < b.len() {
        if s[i..].starts_with("Bearer") && i + 6 < b.len() && b[i + 6].is_ascii_whitespace() {
            let mut j = i + 6;
            while j < b.len() && b[j].is_ascii_whitespace() {
                j += 1;
            }
            let start = j;
            while j < b.len()
                && !b[j].is_ascii_whitespace()
                && b[j] != b'"'
                && b[j] != b'\''
                && b[j] != b','
                && b[j] != b'}'
                && b[j] != b']'
            {
                j += 1;
            }
            spans.push((start, j));
            i = j;
            continue;
        }
        if s[i..].starts_with("sk-") && !s[i..].starts_with("sk-****") {
            let mut j = i + 3;
            while j < b.len() && (b[j].is_ascii_alphanumeric() || b[j] == b'-' || b[j] == b'_') {
                j += 1;
            }
            if j - i > 3 {
                spans.push((i, j));
                i = j;
                continue;
            }
        }
        if b[i] == b'"' || b[i] == b'\'' {
            let q = b[i];
            let mut j = i + 1;
            while j < b.len() && b[j] != q {
                j += 1;
            }
            if j < b.len() {
                let word = &s[i + 1..j];
                let mut k = j + 1;
                while k < b.len() && b[k].is_ascii_whitespace() {
                    k += 1;
                }
                if is_secret_key_word(word) && k < b.len() && (b[k] == b':' || b[k] == b'=') {
                    if let Some((a, c)) = scan_value_after_sep(s, k) {
                        spans.push((a, c));
                        i = c;
                        continue;
                    }
                }
            }
            i += 1;
            continue;
        }
        if b[i].is_ascii_alphabetic() {
            let mut j = i;
            while j < b.len() && (b[j].is_ascii_alphanumeric() || b[j] == b'_') {
                j += 1;
            }
            let word = &s[i..j];
            let mut k = j;
            while k < b.len() && b[k].is_ascii_whitespace() {
                k += 1;
            }
            if is_secret_key_word(word) && k < b.len() && (b[k] == b':' || b[k] == b'=') {
                if let Some((a, c)) = scan_value_after_sep(s, k) {
                    spans.push((a, c));
                    i = c;
                    continue;
                }
            }
            i = j;
            continue;
        }
        i += 1;
    }
    spans
}

fn apply_spans(s: &str, spans: &[(usize, usize)]) -> String {
    let mut out = String::with_capacity(s.len());
    let mut last = 0usize;
    for (a, b) in spans {
        out.push_str(&s[last..*a]);
        out.push_str(&mask_token(&s[*a..*b]));
        last = *b;
    }
    out.push_str(&s[last..]);
    out
}

/// Redact secrets, re-scanning up to 3 passes until the scan finds nothing.
/// Returns (redacted, passes).
pub fn redact_until_clean(s: &str) -> (String, u32) {
    let mut cur = s.to_string();
    let mut passes = 0u32;
    for _ in 0..3 {
        let spans = scan_secrets(&cur);
        if spans.is_empty() {
            break;
        }
        cur = apply_spans(&cur, &spans);
        passes += 1;
    }
    (cur, passes)
}

pub fn redact(s: &str) -> String {
    redact_until_clean(s).0
}

pub fn fixture_secret_leaks(s: &str) -> Vec<(usize, usize)> {
    scan_secrets(s)
}

#[derive(Clone, Debug, PartialEq, Eq, serde::Serialize)]
pub struct ModuleInfo {
    pub path: String,
    pub build_id_or_pdb: String,
}

/// Input for the diagnostic bundle builder (OBS-004/005).
pub struct BundleInput {
    pub versions: String,
    pub compatibility_decision: String,
    pub compatibility_matrix_revision: String,
    pub hardware_fingerprint: String,
    pub routes: Vec<String>,
    pub runtime_profile: String,
    pub fallbacks: Vec<String>,
    pub config_text: String,
    pub recent_errors: Vec<String>,
    pub metrics_window: String,
    pub certification: String,
    pub advisories: Vec<String>,
    pub loaded_modules: Vec<ModuleInfo>,
    pub wer_data: Vec<String>,
    pub snapshot: Option<EngineSnapshot>,
    pub engine_alive: bool,
    pub snapshot_cache: SnapshotCache,
    pub now_ms: u64,
    pub max_size_bytes: usize,
    pub max_section_bytes: usize,
}

impl Default for BundleInput {
    fn default() -> Self {
        Self {
            versions: String::new(),
            compatibility_decision: String::new(),
            compatibility_matrix_revision: String::new(),
            hardware_fingerprint: String::new(),
            routes: Vec::new(),
            runtime_profile: String::new(),
            fallbacks: Vec::new(),
            config_text: String::new(),
            recent_errors: Vec::new(),
            metrics_window: String::new(),
            certification: String::new(),
            advisories: Vec::new(),
            loaded_modules: Vec::new(),
            wer_data: Vec::new(),
            snapshot: None,
            engine_alive: true,
            snapshot_cache: SnapshotCache::new(),
            now_ms: 0,
            max_size_bytes: 262_144,
            max_section_bytes: 65_536,
        }
    }
}

pub struct Bundle {
    pub json: String,
    pub entries: Vec<(String, String)>,
    pub truncated: bool,
    pub used_last_known_good: bool,
    pub freshness_ms: Option<u64>,
}

pub fn build_bundle(input: &BundleInput) -> Bundle {
    let cached = input.snapshot_cache.last_known_good(input.now_ms);
    let (used_last_known_good, freshness_ms) = if input.engine_alive {
        (false, cached.as_ref().map(|pair| pair.1))
    } else {
        (cached.is_some(), cached.as_ref().map(|pair| pair.1))
    };
    let snapshot_source = if used_last_known_good {
        "last-known-good"
    } else if input.snapshot.is_some() || cached.is_some() {
        "cached"
    } else {
        "live"
    };

    let config_clean = redact_until_clean(&input.config_text).0;
    let errors_clean: Vec<String> = input
        .recent_errors
        .iter()
        .map(|e| redact_until_clean(e).0)
        .collect();
    let advisories_clean: Vec<String> = input
        .advisories
        .iter()
        .map(|a| redact_until_clean(a).0)
        .collect();

    let mut obj = serde_json::json!({
        "versions": input.versions,
        "compatibility_decision": input.compatibility_decision,
        "compatibility_matrix_revision": input.compatibility_matrix_revision,
        "hardware_fingerprint": input.hardware_fingerprint,
        "routes": input.routes,
        "runtime_profile": input.runtime_profile,
        "fallbacks": input.fallbacks,
        "config": config_clean,
        "errors": errors_clean,
        "metrics_window": redact_until_clean(&input.metrics_window).0,
        "certification": input.certification,
        "advisories": advisories_clean,
        "loaded_modules": input.loaded_modules,
        "wer": input.wer_data,
        "engine_alive": input.engine_alive,
        "snapshot_source": snapshot_source,
    });
    if let Some(age) = freshness_ms {
        obj["snapshot_freshness_ms"] = serde_json::json!(age);
    }
    let snap = input.snapshot.clone().or_else(|| cached.map(|(s, _)| s));
    if let Some(s) = snap {
        obj["gpu_utilization"] = serde_json::json!(s.gpu_util_pct);
        obj["gpu_temperature_celsius"] = serde_json::json!(s.gpu_temp_c);
        obj["gpu_power_watts"] = serde_json::json!(s.gpu_power_watts);
        obj["vram_bytes"] = serde_json::json!(s.vram_bytes);
        obj["ram_bytes"] = serde_json::json!(s.ram_bytes);
        obj["snapshot_captured_at_ms"] = serde_json::json!(s.captured_at_ms);
        if let Some(a) = &s.active_model_alias {
            obj["active_model_alias"] = serde_json::json!(a);
        }
        if let Some(r) = &s.active_model_revision {
            obj["active_model_revision"] = serde_json::json!(r);
        }
    }
    let mut json = obj.to_string();
    json = redact_until_clean(&json).0;

    let entries: Vec<(String, String)> = vec![
        ("manifest.json".to_string(), json.clone()),
        ("config.txt".to_string(), config_clean.clone()),
        ("errors.txt".to_string(), errors_clean.join("\n")),
        (
            "advisories.json".to_string(),
            serde_json::to_string(&advisories_clean).unwrap_or_default(),
        ),
        (
            "modules.json".to_string(),
            serde_json::to_string(&input.loaded_modules).unwrap_or_default(),
        ),
        (
            "wer.json".to_string(),
            serde_json::to_string(&input.wer_data).unwrap_or_default(),
        ),
        (
            "metrics.txt".to_string(),
            redact_until_clean(&input.metrics_window).0,
        ),
    ];

    if entries
        .iter()
        .any(|(_, v)| v.len() > input.max_section_bytes)
        || entries.iter().map(|(_, v)| v.len()).sum::<usize>() > input.max_size_bytes
    {
        let minimal = serde_json::json!({
            "minimal": true,
            "truncated": true,
            "version": input.versions,
            "config": config_clean.chars().take(200).collect::<String>(),
        });
        let json = redact_until_clean(&minimal.to_string()).0;
        return Bundle {
            json: json.clone(),
            entries: vec![
                ("manifest.json".to_string(), json.clone()),
                (
                    "config.txt".to_string(),
                    config_clean.chars().take(200).collect(),
                ),
            ],
            truncated: true,
            used_last_known_good,
            freshness_ms,
        };
    }

    Bundle {
        json,
        entries,
        truncated: false,
        used_last_known_good,
        freshness_ms,
    }
}

/// Audit entry (design 9). Hash-chained by prev_hash/entry_hash.
#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct AuditEntry {
    pub seq: u64,
    pub ts: u64,
    pub actor: String,
    pub operation: String,
    pub target: String,
    pub result: String,
    pub correlation_id: String,
    pub payload_digest: String,
    pub prev_hash: String,
    pub entry_hash: String,
}

#[derive(Default, Clone)]
pub struct AuditQuery {
    pub actor: Option<String>,
    pub operation: Option<String>,
    pub target: Option<String>,
    pub result: Option<String>,
    pub correlation_id: Option<String>,
    pub since_ms: Option<u64>,
    pub until_ms: Option<u64>,
    pub limit: Option<usize>,
    pub offset: usize,
}

pub fn query_audit(entries: &[AuditEntry], q: &AuditQuery) -> Vec<AuditEntry> {
    let mut out: Vec<AuditEntry> = entries
        .iter()
        .filter(|e| q.actor.as_ref().is_none_or(|v| v == &e.actor))
        .filter(|e| q.operation.as_ref().is_none_or(|v| v == &e.operation))
        .filter(|e| q.target.as_ref().is_none_or(|v| v == &e.target))
        .filter(|e| q.result.as_ref().is_none_or(|v| v == &e.result))
        .filter(|e| {
            q.correlation_id
                .as_ref()
                .is_none_or(|v| v == &e.correlation_id)
        })
        .filter(|e| q.since_ms.is_none_or(|v| e.ts >= v))
        .filter(|e| q.until_ms.is_none_or(|v| e.ts <= v))
        .cloned()
        .collect();
    out.sort_by_key(|e| e.seq);
    if q.offset > 0 {
        out = out.split_off(q.offset.min(out.len()));
    }
    if let Some(limit) = q.limit {
        out.truncate(limit);
    }
    out
}

pub fn verify_audit_chain(entries: &[AuditEntry]) -> bool {
    let mut prev = String::new();
    for e in entries {
        if e.prev_hash != prev {
            return false;
        }
        prev = e.entry_hash.clone();
    }
    true
}

pub const PERCENTILE_METHOD: &str = "nearest-rank";

/// Nearest-rank percentile over an unsorted sample set.
pub fn percentile(samples: &[f64], p: f64) -> f64 {
    if samples.is_empty() || !(0.0..=100.0).contains(&p) {
        return 0.0;
    }
    let mut sorted = samples.to_vec();
    sorted.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
    let n = sorted.len();
    let rank = ((p / 100.0) * n as f64).ceil() as usize;
    let idx = rank.saturating_sub(1).min(n - 1);
    sorted[idx]
}

#[derive(Debug, Clone)]
pub struct RunnerEnv {
    pub thermal_throttled: bool,
    pub on_ac_power: bool,
    pub background_load_pct: f64,
    pub cpu_freq_ratio: f64,
    pub freq_tolerance: f64,
}

impl Default for RunnerEnv {
    fn default() -> Self {
        Self {
            thermal_throttled: false,
            on_ac_power: true,
            background_load_pct: 0.0,
            cpu_freq_ratio: 1.0,
            freq_tolerance: 0.05,
        }
    }
}

pub fn guard_violations(env: &RunnerEnv, max_background_pct: f64) -> Vec<String> {
    let mut v = Vec::new();
    if env.thermal_throttled {
        v.push("thermal-throttling".to_string());
    }
    if !env.on_ac_power {
        v.push("battery-power".to_string());
    }
    if env.background_load_pct > max_background_pct {
        v.push("background-load".to_string());
    }
    if (env.cpu_freq_ratio - 1.0).abs() > env.freq_tolerance {
        v.push("cpu-frequency".to_string());
    }
    v
}

pub fn env_is_valid(env: &RunnerEnv, max_background_pct: f64) -> bool {
    guard_violations(env, max_background_pct).is_empty()
}

pub struct PerfRun {
    pub run_id: String,
    pub metric: String,
    pub samples: Vec<f64>,
    pub env: RunnerEnv,
    pub max_background_pct: f64,
}

impl PerfRun {
    pub fn to_raw_json(&self) -> String {
        let obj = serde_json::json!({
            "run_id": self.run_id,
            "metric": self.metric,
            "samples": self.samples,
            "percentiles": {
                "p50": percentile(&self.samples, 50.0),
                "p90": percentile(&self.samples, 90.0),
                "p95": percentile(&self.samples, 95.0),
                "p99": percentile(&self.samples, 99.0),
            },
            "percentile_method": PERCENTILE_METHOD,
            "valid": env_is_valid(&self.env, self.max_background_pct),
        });
        obj.to_string()
    }
}
