use okaki_lifecycle::{check_integrity, ram_slope, run_cycle, slope, Registry, CYCLE_COUNT};

const MODEL: &str = "test-model";
const DIGEST: &str = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
const VRAM: u64 = 4_000_000_000;
const RAM: u64 = 200_000_000;
const BASELINE_VRAM: u64 = 500_000_000;
const BASELINE_RAM: u64 = 100_000_000;

#[test]
fn hundred_cycles_leave_registry_intact_and_zero_slope() {
    let mut registry = Registry::default();
    let mut samples = Vec::new();
    for cycle in 0..CYCLE_COUNT {
        samples.push(run_cycle(
            &mut registry,
            cycle,
            MODEL,
            DIGEST,
            VRAM,
            RAM,
            BASELINE_VRAM,
            BASELINE_RAM,
            0,
            0,
        ));
    }
    assert_eq!(samples.len(), CYCLE_COUNT);
    assert_eq!(
        slope(&samples),
        0.0,
        "VRAM must not grow monotonically (NFR-R-009)"
    );
    assert_eq!(
        ram_slope(&samples),
        0.0,
        "RAM must not grow monotonically (NFR-R-005)"
    );
    check_integrity(&registry, &samples, BASELINE_VRAM, BASELINE_RAM).unwrap();
}

#[test]
fn leaking_unload_is_detected_by_slope() {
    let mut registry = Registry::default();
    let mut samples = Vec::new();
    for cycle in 0..CYCLE_COUNT {
        samples.push(run_cycle(
            &mut registry,
            cycle,
            MODEL,
            DIGEST,
            VRAM,
            RAM,
            BASELINE_VRAM,
            BASELINE_RAM,
            1_000_000,
            500_000,
        ));
    }
    assert_eq!(slope(&samples), 1_000_000.0);
    assert_eq!(ram_slope(&samples), 500_000.0);
    assert!(check_integrity(&registry, &samples, BASELINE_VRAM, BASELINE_RAM).is_err());
}

#[test]
fn duplicate_load_is_rejected_and_unload_of_missing_fails() {
    let mut registry = Registry::default();
    registry.load(MODEL, DIGEST, VRAM, RAM).unwrap();
    assert!(registry.load(MODEL, DIGEST, VRAM, RAM).is_err());
    assert_eq!(registry.get(MODEL).unwrap().manifest_digest, DIGEST);
    assert_eq!(registry.unload(MODEL).unwrap(), (VRAM, RAM));
    assert!(registry.unload(MODEL).is_err());
    assert!(registry.is_empty());
}

#[test]
fn slope_of_fewer_than_two_samples_is_zero() {
    assert_eq!(slope(&[]), 0.0);
    assert_eq!(
        slope(&[okaki_lifecycle::Sample {
            cycle: 0,
            vram_used_bytes: 1,
            ram_used_bytes: 1
        }]),
        0.0
    );
}

#[test]
fn digest_is_preserved_across_cycles() {
    let mut registry = Registry::default();
    for _ in 0..CYCLE_COUNT {
        registry.load(MODEL, DIGEST, VRAM, RAM).unwrap();
        assert_eq!(registry.get(MODEL).unwrap().manifest_digest, DIGEST);
        registry.unload(MODEL).unwrap();
    }
    assert!(registry.is_empty());
}
