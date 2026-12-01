//! Engine startup lease + orphan reaping (design §10.4, PB-04/05, PR-021).
//!
//! The supervisor records the engine PID in a lease file while the engine
//! runs. At startup it reaps any engine it left behind from a previous
//! crashed/replaced control plane before spawning a new one, so two engines
//! never contend for the GPU (OKK-BOOT-RACE).

use crate::audit::AuditSink;
use serde::{Deserialize, Serialize};
use std::path::Path;

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct LeaseRecord {
    pub pid: u32,
    pub started_at_unix_ms: u64,
    pub version: String,
}

pub fn write_lease(path: &Path, record: &LeaseRecord) -> std::io::Result<()> {
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent)?;
    }
    let json = serde_json::to_vec(record).map_err(std::io::Error::other)?;
    std::fs::write(path, json)
}

pub fn read_lease(path: &Path) -> Option<LeaseRecord> {
    let text = std::fs::read_to_string(path).ok()?;
    serde_json::from_str(&text).ok()
}

pub fn clear_lease(path: &Path) {
    let _ = std::fs::remove_file(path);
}

fn pid_alive(pid: u32) -> bool {
    // Guard against bogus/garbage pids: negative values would address process
    // groups (kill(-1, ..) signals every process the caller can signal).
    if pid < 2 || pid > i32::MAX as u32 {
        return false;
    }
    #[cfg(unix)]
    {
        // signal 0 is the standard "is this pid mine to signal" probe.
        unsafe { libc::kill(pid as libc::pid_t, 0) == 0 }
    }
    #[cfg(windows)]
    {
        let output = std::process::Command::new("tasklist")
            .args(["/FI", &format!("PID eq {pid}"), "/NH"])
            .output();
        match output {
            Ok(out) => String::from_utf8_lossy(&out.stdout).contains(&pid.to_string()),
            Err(_) => false,
        }
    }
}

/// Terminate an orphaned engine found via a live lease. Returns the reaped
/// pid when one was found.
pub fn reap_orphan(path: &Path, sink: &dyn AuditSink) -> Option<u32> {
    let record = read_lease(path)?;
    if !pid_alive(record.pid) {
        clear_lease(path);
        return None;
    }
    sink.audit(
        okaki_errors::codes::OKK_BOOT_RACE,
        &format!(
            "reaped orphaned engine pid {} (started {}, version {}) before boot",
            record.pid, record.started_at_unix_ms, record.version
        ),
    );
    #[cfg(unix)]
    unsafe {
        libc::kill(record.pid as libc::pid_t, libc::SIGTERM);
    }
    #[cfg(windows)]
    {
        let _ = std::process::Command::new("taskkill")
            .args(["/PID", &record.pid.to_string()])
            .status();
    }
    clear_lease(path);
    Some(record.pid)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::audit::RecordingSink;

    fn tmp_lease(name: &str) -> std::path::PathBuf {
        let dir = std::env::temp_dir().join("okaki-lease-tests").join(name);
        let _ = std::fs::create_dir_all(&dir);
        dir.join("engine.lease")
    }

    #[test]
    fn lease_roundtrips() {
        let path = tmp_lease("roundtrip");
        let record = LeaseRecord {
            pid: 4242,
            started_at_unix_ms: 1_700_000_000_000,
            version: "0.0.0".into(),
        };
        write_lease(&path, &record).unwrap();
        assert_eq!(read_lease(&path).unwrap(), record);
        clear_lease(&path);
        assert!(read_lease(&path).is_none());
    }

    #[test]
    fn reap_skips_dead_pid_and_clears_file() {
        let path = tmp_lease("dead");
        write_lease(
            &path,
            &LeaseRecord {
                pid: u32::MAX,
                started_at_unix_ms: 0,
                version: "0.0.0".into(),
            },
        )
        .unwrap();
        let sink = RecordingSink::default();
        assert_eq!(reap_orphan(&path, &sink), None);
        assert!(read_lease(&path).is_none());
    }
}
