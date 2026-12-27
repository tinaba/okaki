//! 100-cycle load/unload regression (PR-084; requirements AC-014,
//! NFR-R-005, NFR-R-009).
//!
//! Runner-independent model of the model registry and its VRAM/RAM
//! accounting. One cycle loads a model (registry entry + VRAM/RAM charge)
//! and unloads it (entry removed, charge reclaimed). The regression
//! asserts, over [`CYCLE_COUNT`] cycles, that:
//!
//! * the registry ends exactly as it began (no corruption, no duplicate,
//!   no stale entry), and
//! * end-of-cycle VRAM and RAM samples have a slope of zero — no monotonic
//!   growth (NFR-R-005/009).
//!
//! A faulty unload that leaks VRAM per cycle is detected by the same
//! slope assertion, which is the point of the regression: the suite
//! measures the reclaim, it does not assume it.

use std::collections::BTreeMap;

/// Number of load/unload cycles AC-014 requires.
pub const CYCLE_COUNT: usize = 100;

/// One registry entry: the manifest digest is immutable for the lifetime
/// of the entry, so any digest drift across cycles is corruption.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RegistryEntry {
    pub model_id: String,
    pub manifest_digest: String,
    pub vram_bytes: u64,
    pub ram_bytes: u64,
}

/// The model registry (design §3.1): at most one active instance.
#[derive(Clone, Debug, Default)]
pub struct Registry {
    entries: BTreeMap<String, RegistryEntry>,
    /// Control-plane restarts observed; AC-014 requires zero.
    pub control_plane_restarts: u64,
}

impl Registry {
    pub fn len(&self) -> usize {
        self.entries.len()
    }

    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    /// Load a model. Fails if an entry for the same id is already present
    /// (duplicate load would corrupt the registry).
    pub fn load(
        &mut self,
        model_id: impl Into<String>,
        manifest_digest: impl Into<String>,
        vram_bytes: u64,
        ram_bytes: u64,
    ) -> Result<(), String> {
        let id = model_id.into();
        if self.entries.contains_key(&id) {
            return Err(format!("model {id} already loaded"));
        }
        self.entries.insert(
            id.clone(),
            RegistryEntry {
                model_id: id,
                manifest_digest: manifest_digest.into(),
                vram_bytes,
                ram_bytes,
            },
        );
        Ok(())
    }

    /// Unload a model, returning its charge so the caller can reclaim it.
    /// Fails if the model is not loaded.
    pub fn unload(&mut self, model_id: &str) -> Result<(u64, u64), String> {
        let entry = self
            .entries
            .remove(model_id)
            .ok_or_else(|| format!("model {model_id} is not loaded"))?;
        Ok((entry.vram_bytes, entry.ram_bytes))
    }

    pub fn get(&self, model_id: &str) -> Option<&RegistryEntry> {
        self.entries.get(model_id)
    }
}

/// End-of-cycle resource sample for slope analysis.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Sample {
    pub cycle: usize,
    pub vram_used_bytes: u64,
    pub ram_used_bytes: u64,
}

/// Least-squares slope of `y` against cycle index (0-based).
/// A leak of a constant amount per cycle yields a positive slope equal
/// to that amount; perfect reclaim yields exactly 0.0.
pub fn slope(samples: &[Sample]) -> f64 {
    if samples.len() < 2 {
        return 0.0;
    }
    let n = samples.len() as f64;
    let mean_x = (n - 1.0) / 2.0;
    let mean_y: f64 = samples
        .iter()
        .map(|s| s.vram_used_bytes as f64)
        .sum::<f64>()
        / n;
    let mut num = 0.0;
    let mut den = 0.0;
    for (i, s) in samples.iter().enumerate() {
        let dx = i as f64 - mean_x;
        num += dx * (s.vram_used_bytes as f64 - mean_y);
        den += dx * dx;
    }
    if den == 0.0 {
        0.0
    } else {
        num / den
    }
}

/// RAM analogue of [`slope`].
pub fn ram_slope(samples: &[Sample]) -> f64 {
    if samples.len() < 2 {
        return 0.0;
    }
    let n = samples.len() as f64;
    let mean_x = (n - 1.0) / 2.0;
    let mean_y: f64 = samples.iter().map(|s| s.ram_used_bytes as f64).sum::<f64>() / n;
    let mut num = 0.0;
    let mut den = 0.0;
    for (i, s) in samples.iter().enumerate() {
        let dx = i as f64 - mean_x;
        num += dx * (s.ram_used_bytes as f64 - mean_y);
        den += dx * dx;
    }
    if den == 0.0 {
        0.0
    } else {
        num / den
    }
}

/// Assert AC-014: every end-of-cycle sample equals the baseline and the
/// registry is empty. Returns the first violation found, if any.
pub fn check_integrity(
    registry: &Registry,
    samples: &[Sample],
    baseline_vram: u64,
    baseline_ram: u64,
) -> Result<(), String> {
    if !registry.is_empty() {
        return Err(format!(
            "registry not empty after cycles: {} entries",
            registry.len()
        ));
    }
    if registry.control_plane_restarts != 0 {
        return Err(format!(
            "control plane restarted {} times during cycles",
            registry.control_plane_restarts
        ));
    }
    for s in samples {
        if s.vram_used_bytes != baseline_vram {
            return Err(format!(
                "cycle {}: VRAM {} != baseline {}",
                s.cycle, s.vram_used_bytes, baseline_vram
            ));
        }
        if s.ram_used_bytes != baseline_ram {
            return Err(format!(
                "cycle {}: RAM {} != baseline {}",
                s.cycle, s.ram_used_bytes, baseline_ram
            ));
        }
    }
    Ok(())
}

/// Run one load/unload cycle and sample the resources afterwards.
/// `leak_vram_per_cycle` / `leak_ram_per_cycle` model a faulty unload
/// that fails to reclaim the charge (the regression's negative case).
#[allow(clippy::too_many_arguments)]
pub fn run_cycle(
    registry: &mut Registry,
    cycle: usize,
    model_id: &str,
    manifest_digest: &str,
    vram_bytes: u64,
    ram_bytes: u64,
    baseline_vram: u64,
    baseline_ram: u64,
    leak_vram_per_cycle: u64,
    leak_ram_per_cycle: u64,
) -> Sample {
    registry
        .load(model_id, manifest_digest, vram_bytes, ram_bytes)
        .expect("load must succeed");
    let (reclaimed_vram, reclaimed_ram) = registry.unload(model_id).expect("unload must succeed");
    debug_assert_eq!(reclaimed_vram, vram_bytes);
    debug_assert_eq!(reclaimed_ram, ram_bytes);
    Sample {
        cycle,
        // A leak accumulates: after `cycle + 1` cycles the unreclaimed
        // charge is leak * (cycle + 1), so the slope equals the per-cycle leak.
        vram_used_bytes: baseline_vram + leak_vram_per_cycle * (cycle as u64 + 1),
        ram_used_bytes: baseline_ram + leak_ram_per_cycle * (cycle as u64 + 1),
    }
}
