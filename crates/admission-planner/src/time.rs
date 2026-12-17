//! Minimal RFC 3339 (UTC) timestamp formatting for plan `created_at`
//! (Appendix A.3 `created_at: ISO-8601`).
//!
//! Hand-rolled to avoid adding a datetime dependency to the control plane:
//! the civil-date conversion is Howard Hinnant's `civil_from_days`
//! algorithm, which is exact for the full range of `u64` epoch seconds.

use std::time::{SystemTime, UNIX_EPOCH};

/// Days since the Unix epoch -> `(year, month, day)` (proleptic Gregorian).
fn civil_from_days(days: i64) -> (i64, u32, u32) {
    let z = days + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let day_of_era = z - era * 146_097;
    let year_of_era =
        (day_of_era - day_of_era / 1_460 + day_of_era / 36_524 - day_of_era / 146_096) / 365;
    let year = year_of_era + era * 400;
    let day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let shifted_month = (5 * day_of_year + 2) / 153;
    let day = (day_of_year - (153 * shifted_month + 2) / 5 + 1) as u32;
    let month = if shifted_month < 10 {
        shifted_month + 3
    } else {
        shifted_month - 9
    } as u32;
    let year = if month <= 2 { year + 1 } else { year };
    (year, month, day)
}

/// Format `SystemTime` as RFC 3339 UTC with nanosecond precision, e.g.
/// `2026-12-17T03:04:05.678912512Z`. Times before the Unix epoch are clamped
/// to the epoch (fail-safe, never panics).
pub fn rfc3339_utc(time: SystemTime) -> String {
    let duration = time.duration_since(UNIX_EPOCH).unwrap_or_default();
    let secs = duration.as_secs() as i64;
    let nanos = duration.subsec_nanos();
    let days = secs.div_euclid(86_400);
    let rest = secs.rem_euclid(86_400);
    let (year, month, day) = civil_from_days(days);
    format!(
        "{year:04}-{month:02}-{day:02}T{:02}:{:02}:{:02}.{nanos:09}Z",
        rest / 3_600,
        (rest % 3_600) / 60,
        rest % 60
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn formats_known_timestamp() {
        // 1_765_940_645 == 2025-12-17T03:04:05Z.
        let t = UNIX_EPOCH + std::time::Duration::from_secs(1_765_940_645);
        assert_eq!(
            rfc3339_utc(t),
            "2025-12-17T03:04:05.000000000Z",
            "known epoch-second mapping"
        );
    }

    #[test]
    fn formats_epoch_and_leap_day() {
        assert_eq!(rfc3339_utc(UNIX_EPOCH), "1970-01-01T00:00:00.000000000Z");
        let leap = UNIX_EPOCH + std::time::Duration::from_secs(1_709_164_800);
        assert_eq!(rfc3339_utc(leap), "2024-02-29T00:00:00.000000000Z");
    }
}
