//! Deterministic memory-budget model (design §6.1).
//!
//! ```text
//! VRAM_required(g) = weights_gpu(g) + kv_cache_bytes + activation_peak
//!                  + backend_workspace + cuda_context_fixed
//!                  + fragmentation_reserve + safety_reserve + display_reserve
//! RAM_required(g)  = weights_host(g) + pinned_staging_pool + runtime_fixed
//!                  + kv_overflow_headroom (CAPACITY profiles only)
//!                  + activation_peak (g == 0 only)
//! ```
//!
//! `g` is the number of transformer layers placed on the GPU. For `g == 0`
//! (CPU placement) there is no VRAM requirement, and the KV cache is
//! host-resident, so `kv_cache_bytes` is accounted in `RAM_required(0)`
//! instead (a CPU plan that ignores its KV cache would over-commit RAM). For
//! the same reason, CPU-resident activations (RT-MEM-003) are charged to
//! `RAM_required(0)`; GPU-resident activations stay in `VRAM_required`.
//!
//! The reserve constants below are planner-level defaults required to make
//! the model computable before the compatibility matrix carries measured
//! values (design §6.1 leaves them to matrix data / PR-028 calibration).
//! They are documented here, deterministic, and never silently varied.

use crate::error::PlannerError;
use crate::request::DryRunRequest;

/// Minimum VRAM safety reserve: max(2 GiB, 10% of physical VRAM) plus all
/// externally committed memory (RT-MEM-004).
pub const SAFETY_RESERVE_MIN_BYTES: u64 = 2 * 1024 * 1024 * 1024;
/// The 10% term of the safety reserve, as a denominator.
pub const SAFETY_RESERVE_FRACTION_DEN: u64 = 10;
/// Fragmentation reserve: 5% of the GPU-resident weights.
pub const FRAGMENTATION_RESERVE_DEN: u64 = 20;
/// Activation peak bytes per touched element (f32 activations).
pub const ACTIVATION_BYTES_PER_ELEMENT: u64 = 4;
/// Backend workspace (cuBLASLt plan sets); GPU placements only.
pub const BACKEND_WORKSPACE_BYTES: u64 = 256 * 1024 * 1024;
/// Fixed CUDA context cost; GPU placements only.
pub const CUDA_CONTEXT_FIXED_BYTES: u64 = 512 * 1024 * 1024;
/// Pinned staging pool sized as a factor of one layer's weights.
pub const PINNED_STAGING_POOL_FACTOR: u64 = 2;
/// Fixed runtime allocations on the host.
pub const RUNTIME_FIXED_BYTES: u64 = 256 * 1024 * 1024;
/// Default display reserve used when display usage was not observed.
pub const DISPLAY_RESERVE_DEFAULT_BYTES: u64 = 1024 * 1024 * 1024;

/// Total KV-cache bytes for the requested concurrency:
/// `slots * context_limit_tokens * kv_bytes_per_slot_token`.
pub fn kv_cache_bytes(req: &DryRunRequest) -> Result<u64, PlannerError> {
    let slots =
        u64::try_from(req.slots).map_err(|_| PlannerError::Overflow { term: "kv_cache" })?;
    let context = u64::try_from(req.context_limit_tokens)
        .map_err(|_| PlannerError::Overflow { term: "kv_cache" })?;
    slots
        .checked_mul(context)
        .and_then(|v| v.checked_mul(req.kv_bytes_per_slot_token))
        .ok_or(PlannerError::Overflow { term: "kv_cache" })
}

fn weights_gpu_bytes(req: &DryRunRequest, gpu_layers: u64) -> Result<u64, PlannerError> {
    if gpu_layers == 0 {
        return Ok(0);
    }
    let per_layer =
        req.per_layer_weight_bytes
            .checked_mul(gpu_layers)
            .ok_or(PlannerError::Overflow {
                term: "weights_gpu",
            })?;
    per_layer
        .checked_add(req.non_layer_weight_bytes)
        .ok_or(PlannerError::Overflow {
            term: "weights_gpu",
        })
}

fn weights_host_bytes(req: &DryRunRequest, gpu_layers: u64) -> Result<u64, PlannerError> {
    let total = u64::try_from(req.total_layers).map_err(|_| PlannerError::Overflow {
        term: "weights_host",
    })?;
    if gpu_layers >= total {
        return Ok(0);
    }
    let resident = total - gpu_layers;
    let host = req
        .per_layer_weight_bytes
        .checked_mul(resident)
        .ok_or(PlannerError::Overflow {
            term: "weights_host",
        })?;
    if gpu_layers == 0 {
        return host
            .checked_add(req.non_layer_weight_bytes)
            .ok_or(PlannerError::Overflow {
                term: "weights_host",
            });
    }
    Ok(host)
}

fn activation_peak_bytes(req: &DryRunRequest) -> Result<u64, PlannerError> {
    let slots = u64::try_from(req.slots).map_err(|_| PlannerError::Overflow {
        term: "activation_peak",
    })?;
    let micro_batch = u64::try_from(req.micro_batch).map_err(|_| PlannerError::Overflow {
        term: "activation_peak",
    })?;
    let hidden = u64::try_from(req.hidden_size).map_err(|_| PlannerError::Overflow {
        term: "activation_peak",
    })?;
    let vocab = u64::try_from(req.vocab_size).map_err(|_| PlannerError::Overflow {
        term: "activation_peak",
    })?;
    let hidden_plus_vocab = hidden.checked_add(vocab).ok_or(PlannerError::Overflow {
        term: "activation_peak",
    })?;
    slots
        .checked_mul(micro_batch)
        .and_then(|v| v.checked_mul(hidden_plus_vocab))
        .and_then(|v| v.checked_mul(ACTIVATION_BYTES_PER_ELEMENT))
        .ok_or(PlannerError::Overflow {
            term: "activation_peak",
        })
}

fn pinned_staging_bytes(req: &DryRunRequest) -> Result<u64, PlannerError> {
    req.per_layer_weight_bytes
        .checked_mul(PINNED_STAGING_POOL_FACTOR)
        .ok_or(PlannerError::Overflow {
            term: "pinned_staging",
        })
}

fn safety_reserve_bytes(req: &DryRunRequest) -> Result<u64, PlannerError> {
    let fraction = req
        .total_memory_bytes
        .checked_div(SAFETY_RESERVE_FRACTION_DEN)
        .ok_or(PlannerError::Overflow {
            term: "safety_reserve",
        })?;
    let base = fraction.max(SAFETY_RESERVE_MIN_BYTES);
    base.checked_add(req.external_committed_bytes)
        .ok_or(PlannerError::Overflow {
            term: "safety_reserve",
        })
}

fn display_reserve_bytes(req: &DryRunRequest) -> u64 {
    req.display_used_bytes
        .unwrap_or(DISPLAY_RESERVE_DEFAULT_BYTES)
}

/// `VRAM_required(g)` exactly as decomposed above; `g == 0` has no VRAM
/// requirement and returns 0.
pub fn vram_required_bytes(req: &DryRunRequest, gpu_layers: u64) -> Result<u64, PlannerError> {
    if gpu_layers == 0 {
        return Ok(0);
    }
    let weights = weights_gpu_bytes(req, gpu_layers)?;
    let fragmentation =
        weights
            .checked_div(FRAGMENTATION_RESERVE_DEN)
            .ok_or(PlannerError::Overflow {
                term: "fragmentation_reserve",
            })?;
    let mut total = weights;
    for term in [
        kv_cache_bytes(req)?,
        activation_peak_bytes(req)?,
        BACKEND_WORKSPACE_BYTES,
        CUDA_CONTEXT_FIXED_BYTES,
        fragmentation,
        safety_reserve_bytes(req)?,
        display_reserve_bytes(req),
    ] {
        total = total.checked_add(term).ok_or(PlannerError::Overflow {
            term: "vram_required",
        })?;
    }
    Ok(total)
}

/// `RAM_required(g)` exactly as decomposed above; for `g == 0` the KV cache
/// is host-resident (see module docs).
pub fn ram_required_bytes(req: &DryRunRequest, gpu_layers: u64) -> Result<u64, PlannerError> {
    let host = weights_host_bytes(req, gpu_layers)?
        .checked_add(pinned_staging_bytes(req)?)
        .and_then(|v| v.checked_add(RUNTIME_FIXED_BYTES))
        .ok_or(PlannerError::Overflow {
            term: "ram_required",
        })?;
    if gpu_layers == 0 {
        let mut total = host
            .checked_add(kv_cache_bytes(req)?)
            .ok_or(PlannerError::Overflow {
                term: "ram_required",
            })?;
        total = total
            .checked_add(activation_peak_bytes(req)?)
            .ok_or(PlannerError::Overflow {
                term: "ram_required",
            })?;
        return Ok(total);
    }
    if req.runtime_profile == "CAPACITY" {
        return host
            .checked_add(kv_cache_bytes(req)?)
            .ok_or(PlannerError::Overflow {
                term: "ram_required",
            });
    }
    Ok(host)
}

/// A GPU-resident placement `g` fits when both its VRAM and host-RAM
/// requirements are within the observed budgets.
pub fn gpu_placement_fits(req: &DryRunRequest, gpu_layers: u64) -> Result<bool, PlannerError> {
    Ok(
        vram_required_bytes(req, gpu_layers)? <= req.total_memory_bytes
            && ram_required_bytes(req, gpu_layers)? <= req.available_host_memory_bytes,
    )
}

/// A CPU-only placement (`g == 0`) fits when its host-RAM requirement (which
/// includes the host-resident KV cache) is within the observed budget.
pub fn cpu_placement_fits(req: &DryRunRequest) -> Result<bool, PlannerError> {
    Ok(ram_required_bytes(req, 0)? <= req.available_host_memory_bytes)
}
