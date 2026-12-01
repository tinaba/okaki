//! Temporary hand-seeded constants.
//!
//! WARNING: this module is a placeholder until the `schema/errors.yaml` code
//! generator (PR-004) takes over. Do not add codes here.

pub const OKK_CPV_0001: &str = "OKK-CPV-0001";
pub const OKK_SEC_0101: &str = "OKK-SEC-0101";
pub const OKK_SVC_0102: &str = "OKK-SVC-0102";
pub const OKK_ENG_BINARY_MISSING: &str = "OKK-ENG-BINARY-MISSING";
pub const OKK_ENG_START_FAILED: &str = "OKK-ENG-START-FAILED";
pub const OKK_BOOT_RACE: &str = "OKK-BOOT-RACE";
pub const OKK_ENG_CRASH: &str = "OKK-ENG-CRASH";
pub const OKK_ENG_HANG: &str = "OKK-ENG-HANG";

pub const ALL_CODES: &[&str] = &[
    OKK_CPV_0001,
    OKK_SEC_0101,
    OKK_SVC_0102,
    OKK_ENG_BINARY_MISSING,
    OKK_ENG_START_FAILED,
    OKK_BOOT_RACE,
    OKK_ENG_CRASH,
    OKK_ENG_HANG,
];
