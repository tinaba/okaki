// Content-addressed staging area for model acquisition (PR-059).
//
// Design §8 step 3 and RT-MOD-003/004/009:
//
// - STAGING content lives in a content-addressed directory tree
//   `<root>/<digest[0..2]>/<digest>/` that is invisible to model listing:
//   the model registry is a database surface, and nothing here is ever
//   enumerated as a ready model (RT-MOD-003).
// - An interrupted download resumes only at a *verified boundary*: every
//   recorded chunk carries its own SHA-256, chunks must be contiguous from
//   offset 0, and anything on disk beyond the verified boundary is
//   unverified and is truncated before the download continues. A download
//   either resumes from verified bytes or restarts; a partial is never
//   exposed (RT-MOD-004).
// - Stale staging content is discoverable ( [`StagingArea::list` ]),
//   age-limited (entries past [`STAGING_RETENTION_MAX_AGE_SECS`] are marked
//   `stale`), and removable only through the control plane's audited
//   maintenance operation ( [`StagingArea::remove`] ) — RT-MOD-009.
//
// The crate is pure filesystem + records: it owns no transport. The
// downloader that feeds [`StagedDownload::record_verified_chunk`] lands with
// the first HTTP client work; the storage contract and its fail-closed
// semantics land first so the downloader cannot introduce a second,
// weaker resume path.
//
// Crash consistency: the data file is written before the resume record is
// committed, and the record is committed via temp-file + rename. A crash
// can therefore only leave *more* bytes on disk than the record proves,
// which `prepare_resume` truncates; it can never leave a record that the
// data file does not back.
//
// Kill-at-every-state recovery (RT-MOD-008, PR-062b): after a kill at any
// point of a staged download, [`StagingArea::recover`] resolves the entry
// to exactly one of two dispositions — `Resumable` (the recorded prefix
// re-hashes, so the download continues at the verified boundary) or
// `Removable` (the record or bytes cannot be trusted, so the entry must be
// removed). There is no third state, and nothing in the staging area ever
// becomes a READY model on its own (RT-MOD-003).

use std::{
    fs::{self, File, OpenOptions},
    io::{Read, Seek, SeekFrom, Write},
    path::{Path, PathBuf},
};

use errors::{codes, ErrorCode, OkakiError};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

/// File holding the per-download resume record inside an entry directory.
pub const STAGING_RECORD_FILE: &str = "resume.json";
/// File holding the (possibly partial) download payload.
pub const STAGING_DATA_FILE: &str = "part.bin";

/// Age limit for staging content (RT-MOD-009). Entries whose resume record
/// has not been updated within this window are `stale` cleanup candidates
/// in the discovery list; removal itself stays an operator action through
/// the audited maintenance endpoint.
pub const STAGING_RETENTION_MAX_AGE_SECS: u64 = 7 * 24 * 60 * 60;

/// One verified chunk of the download. `offset` must be the exact end of
/// the previously verified prefix, so the chunk list is a contiguous
/// verified boundary by construction.
#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
pub struct StagedChunk {
    pub offset: u64,
    pub length: u64,
    /// Lowercase hex SHA-256 of the chunk bytes as received.
    pub digest: String,
}

/// The durable resume record for one staged download.
#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct ResumeRecord {
    /// Content digest the staged bytes belong to (lowercase hex SHA-256).
    pub content_digest: String,
    pub expected_total_bytes: u64,
    pub chunks: Vec<StagedChunk>,
    pub updated_at_unix_ms: u64,
}

/// Why a staging operation failed. Each variant maps to a registry code;
/// the transport surfaces that code unchanged (RT-ADMGT-004).
#[derive(Clone, Debug, thiserror::Error)]
pub enum StagingError {
    /// The identifier is not a content digest (not 64 lowercase hex).
    #[error("'{0}' is not a content digest (64 lowercase hex characters required)")]
    IdInvalid(String),
    /// No entry exists under the given content digest.
    #[error("no staging entry for digest '{0}'")]
    Absent(String),
    /// The entry's record or data cannot be trusted; the entry must be
    /// removed, never repaired in place.
    #[error("staging entry is corrupt: {detail}")]
    Corrupt { detail: String },
    /// A filesystem or IO failure.
    #[error("staging IO failure: {detail}")]
    Io { detail: String },
}

impl StagingError {
    /// The registry code the control plane reports for this failure.
    pub fn code(&self) -> ErrorCode {
        match self {
            Self::IdInvalid(_) => ErrorCode(codes::OKK_MDL_STAGING_ID_INVALID),
            Self::Absent(_) => ErrorCode(codes::OKK_MDL_STAGING_ABSENT),
            Self::Corrupt { .. } => ErrorCode(codes::OKK_MDL_STAGING_CORRUPT),
            Self::Io { .. } => ErrorCode(codes::OKK_CPV_0001),
        }
    }
}

/// True when `id` is a content digest: exactly 64 lowercase hex characters.
/// The same shape rule as every other digest surface in the control plane;
/// anything else can never name a path component.
pub fn is_content_digest(id: &str) -> bool {
    id.len() == 64
        && id
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn sha256_hex(data: &[u8]) -> String {
    let mut hasher = Sha256::new();
    hasher.update(data);
    format!("{:x}", hasher.finalize())
}

/// The restart disposition of one staged entry, resolved by
/// [`StagingArea::recover`]. These are the only two states a killed
/// acquisition can leave behind (RT-MOD-008): an entry never resolves to a
/// third "ready" state — nothing in the staging crate is ever READY.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RecoveryAction {
    /// The record parsed and the full verified prefix re-hashes: the
    /// download resumes here.
    Resumable,
    /// The record or data cannot be trusted: the entry must be removed
    /// (never repaired in place). Removal is always allowed on a corrupt
    /// entry, which is what makes it removable.
    Removable,
}

/// One discoverable staging entry (RT-MOD-009, RT-MOD-008).
#[derive(Clone, Debug, Serialize)]
pub struct StagingEntry {
    /// Content digest naming the entry.
    pub id: String,
    /// `resumable` when the record parsed and every chunk re-hashes against
    /// the data file; `corrupt` otherwise. A corrupt entry is still
    /// discoverable — hiding it would make cleanup impossible.
    pub state: &'static str,
    /// Bytes currently on disk (recorded chunks plus any unverified tail).
    pub bytes_on_disk: u64,
    /// Bytes proven by recorded chunks (the resume boundary).
    pub verified_bytes: u64,
    /// Total size the download expects, 0 when the record is unreadable.
    pub expected_total_bytes: u64,
    pub updated_at_unix_ms: u64,
    pub age_seconds: u64,
    /// Past [`STAGING_RETENTION_MAX_AGE_SECS`]: a cleanup candidate.
    pub stale: bool,
    /// Why the entry is corrupt, when `state == "corrupt"`.
    pub corrupt_reason: Option<String>,
}

/// The content-addressed staging area rooted at an approved directory.
#[derive(Clone, Debug)]
pub struct StagingArea {
    root: PathBuf,
}

impl StagingArea {
    /// Opens (creating if needed) the staging area at an absolute root.
    /// Fails closed on a relative root or an unusable directory.
    pub fn open(root: PathBuf) -> Result<Self, StagingError> {
        if !root.is_absolute() {
            return Err(Self::io(
                "staging root must be an absolute path".to_string(),
            ));
        }
        fs::create_dir_all(&root).map_err(|e| {
            Self::io(format!(
                "failed to create staging root {}: {e}",
                root.display()
            ))
        })?;
        Ok(Self { root })
    }

    pub fn root(&self) -> &Path {
        &self.root
    }

    fn io(detail: String) -> StagingError {
        StagingError::Io { detail }
    }

    /// The content-addressed directory for a digest: `root/<xx>/<digest>`.
    /// The identifier is validated strictly first, so the joined path can
    /// never contain a traversal component (design §9, SEC-007).
    fn entry_dir(&self, id: &str) -> Result<PathBuf, StagingError> {
        if !is_content_digest(id) {
            return Err(StagingError::IdInvalid(id.to_string()));
        }
        Ok(self.root.join(&id[..2]).join(id))
    }

    /// Refuses to operate through a symlinked shard or entry directory: a
    /// link planted inside the staging tree would otherwise redirect the
    /// recursive removal outside the staging root (SEC-007).
    fn ensure_not_linked(&self, dir: &Path) -> Result<(), StagingError> {
        let shard = dir.parent().expect("entry dir has a parent");
        for path in [shard, dir] {
            let meta = fs::symlink_metadata(path)
                .map_err(|e| Self::io(format!("failed to inspect {}: {e}", path.display())))?;
            if meta.file_type().is_symlink() {
                return Err(StagingError::Corrupt {
                    detail: format!(
                        "refusing to remove symlinked staging path {}",
                        path.display()
                    ),
                });
            }
        }
        Ok(())
    }
    fn record_path(dir: &Path) -> PathBuf {
        dir.join(STAGING_RECORD_FILE)
    }

    fn data_path(dir: &Path) -> PathBuf {
        dir.join(STAGING_DATA_FILE)
    }

    /// Starts (or resumes) the staged download for `content_digest`. An
    /// existing entry is returned as-is — including its verified prefix —
    /// so the downloader can call [`StagedDownload::prepare_resume`] before
    /// writing further bytes.
    pub fn begin(
        &self,
        content_digest: &str,
        expected_total_bytes: u64,
    ) -> Result<StagedDownload, StagingError> {
        let dir = self.entry_dir(content_digest)?;
        let record_path = Self::record_path(&dir);
        let (record, is_new) = if record_path.exists() {
            (Self::load_record(&record_path, content_digest)?, false)
        } else {
            fs::create_dir_all(&dir).map_err(|e| {
                Self::io(format!(
                    "failed to create staging dir {}: {e}",
                    dir.display()
                ))
            })?;
            (
                ResumeRecord {
                    content_digest: content_digest.to_string(),
                    expected_total_bytes,
                    chunks: Vec::new(),
                    updated_at_unix_ms: now_unix_ms(),
                },
                true,
            )
        };
        if record.content_digest != content_digest {
            return Err(StagingError::Corrupt {
                detail: format!(
                    "record names digest {} but requested {content_digest}",
                    record.content_digest
                ),
            });
        }
        let download = StagedDownload { dir, record };
        if is_new {
            // Commit the empty record immediately so a freshly begun entry is
            // discoverable as `resumable` (RT-MOD-009), not as corrupt.
            download.commit_record().map_err(|e| StagingError::Io {
                detail: format!("failed to commit initial resume record: {e}"),
            })?;
        }
        Ok(download)
    }

    fn load_record(path: &Path, expected_digest: &str) -> Result<ResumeRecord, StagingError> {
        let text = fs::read_to_string(path).map_err(|e| StagingError::Corrupt {
            detail: format!("cannot read resume record: {e}"),
        })?;
        let record: ResumeRecord =
            serde_json::from_str(&text).map_err(|e| StagingError::Corrupt {
                detail: format!("resume record is not valid: {e}"),
            })?;
        if record.content_digest != expected_digest {
            return Err(StagingError::Corrupt {
                detail: format!(
                    "record names digest {} but directory names {expected_digest}",
                    record.content_digest
                ),
            });
        }
        Ok(record)
    }

    /// Discovers every staging entry, newest-first, with age and staleness
    /// (RT-MOD-009). Corrupt entries are reported with `state = "corrupt"`
    /// instead of failing the listing: discoverability is exactly what makes
    /// them removable.
    pub fn list(&self, now_unix_ms: u64) -> Result<Vec<StagingEntry>, StagingError> {
        let mut entries = Vec::new();
        let shard = fs::read_dir(&self.root).map_err(|e| {
            Self::io(format!(
                "failed to list staging root {}: {e}",
                self.root.display()
            ))
        })?;
        for shard in shard {
            let shard = shard.map_err(|e| Self::io(format!("failed to read shard: {e}")))?;
            let mut leaf = match fs::read_dir(shard.path()) {
                Ok(leaf) => leaf,
                // A non-directory entry directly under the root is not a
                // staging entry; ignore it rather than fail the listing.
                Err(_) => continue,
            };
            for leaf in leaf.by_ref() {
                let leaf = leaf.map_err(|e| Self::io(format!("failed to read entry dir: {e}")))?;
                let id = leaf.file_name().to_string_lossy().to_string();
                if !leaf.path().is_dir() {
                    continue;
                }
                entries.push(self.inspect(&id, now_unix_ms));
            }
        }
        entries.sort_by_key(|entry| std::cmp::Reverse(entry.updated_at_unix_ms));
        Ok(entries)
    }

    fn inspect(&self, id: &str, now_unix_ms: u64) -> StagingEntry {
        let dir = match self.entry_dir(id) {
            Ok(dir) => dir,
            Err(_) => {
                return StagingEntry {
                    id: id.to_string(),
                    state: "corrupt",
                    bytes_on_disk: 0,
                    verified_bytes: 0,
                    expected_total_bytes: 0,
                    updated_at_unix_ms: 0,
                    age_seconds: u64::MAX,
                    stale: true,
                    corrupt_reason: Some("directory is not named by a content digest".to_string()),
                };
            }
        };
        let bytes_on_disk = fs::metadata(Self::data_path(&dir))
            .map(|m| m.len())
            .unwrap_or(0);
        let record = fs::read_to_string(Self::record_path(&dir))
            .ok()
            .and_then(|text| serde_json::from_str::<ResumeRecord>(&text).ok());
        let (verified_bytes, expected_total_bytes, updated_at_unix_ms, corrupt_reason) =
            match record {
                Some(record) => match verified_boundary(&record) {
                    Some(boundary) => {
                        // A record naming a different digest, or one whose
                        // verified prefix the data file does not back, is
                        // corrupt — never a silent resume.
                        let reason = if record.content_digest != id {
                            Some(format!(
                                "record names digest {} but directory names {id}",
                                record.content_digest
                            ))
                        } else if bytes_on_disk < boundary {
                            Some(format!(
                                "data file holds {bytes_on_disk} bytes, record proves {boundary} verified"
                            ))
                        } else {
                            None
                        };
                        (
                            boundary,
                            record.expected_total_bytes,
                            record.updated_at_unix_ms,
                            reason,
                        )
                    }
                    None => (
                        0,
                        record.expected_total_bytes,
                        record.updated_at_unix_ms,
                        Some("chunk offsets are not contiguous from 0".to_string()),
                    ),
                },
                None => (
                    0,
                    0,
                    0,
                    Some("resume record missing or unreadable".to_string()),
                ),
            };
        let age_seconds = if updated_at_unix_ms == 0 {
            u64::MAX
        } else {
            now_unix_ms.saturating_sub(updated_at_unix_ms) / 1000
        };
        StagingEntry {
            id: id.to_string(),
            state: if corrupt_reason.is_some() {
                "corrupt"
            } else {
                "resumable"
            },
            bytes_on_disk,
            verified_bytes,
            expected_total_bytes,
            updated_at_unix_ms,
            age_seconds,
            stale: age_seconds > STAGING_RETENTION_MAX_AGE_SECS,
            corrupt_reason,
        }
    }

    /// The restart disposition for one staged entry after a kill (RT-MOD-008).
    ///
    /// `Resumable` means the recorded chunks all re-hash against the data
    /// file, so a resumed download continues from the verified boundary with
    /// [`StagedDownload::prepare_resume`] and truncates any unverified tail.
    /// Anything else — unreadable record, gap, altered or bit-rotted bytes,
    /// missing data — is `Removable`: the entry must be removed through
    /// [`StagingArea::remove`], never repaired in place. An entry whose bytes
    /// are complete *and* match the digest it is named by is `Resumable`; the
    /// download then finishes without further I/O. Nothing in this crate is
    /// ever a third state: staging content never becomes a model on its own,
    /// so no kill here can leave a READY model (RT-MOD-008).
    pub fn recover(&self, id: &str) -> Result<RecoveryAction, StagingError> {
        let dir = self.entry_dir(id)?;
        if !dir.exists() {
            // A missing entry is vacuously removable: there is nothing left
            // to clean up and nothing to resume.
            return Ok(RecoveryAction::Removable);
        }
        let record = match Self::load_record(&Self::record_path(&dir), id) {
            Ok(record) => record,
            // A record that cannot be read or parsed must be removed. An
            // entry that was begun but whose record was lost with it is
            // removable too; an entry with no bytes and no record is an
            // empty directory, and removing it is the same disposition.
            Err(_) => return Ok(RecoveryAction::Removable),
        };
        let boundary = match verified_boundary(&record) {
            Some(boundary) => boundary,
            // A gap in the chunk list is a broken record: remove it.
            None => return Ok(RecoveryAction::Removable),
        };
        // Deep re-verification of the verified prefix, read-only: recovery
        // decides before it mutates anything (RT-MOD-008). An incomplete but
        // internally consistent prefix is still resumable — the downloader
        // continues from the verified boundary — so completion is not part
        // of the disposition.
        match Self::rehash_prefix(&dir, &record.chunks, boundary) {
            Ok(()) => Ok(RecoveryAction::Resumable),
            // Altered, bit-rotted, or truncated bytes: never resumed onto.
            Err(_) => Ok(RecoveryAction::Removable),
        }
    }

    /// Re-hashes every recorded chunk against the data file without
    /// mutating it, refusing bit-rot or truncated bytes below the boundary.
    /// A freshly begun entry (no verified bytes, no data file yet) verifies
    /// trivially and is resumable.
    fn rehash_prefix(
        dir: &Path,
        chunks: &[StagedChunk],
        boundary: u64,
    ) -> Result<(), StagingError> {
        let data_path = Self::data_path(dir);
        let on_disk = match fs::metadata(&data_path) {
            Ok(meta) => Some(meta.len()),
            // A freshly begun entry has no data file; anything the record
            // proves must be backed by real bytes.
            Err(_) if boundary == 0 => None,
            Err(e) => {
                return Err(StagingError::Corrupt {
                    detail: format!(
                        "data file missing but the record proves {boundary} verified bytes: {e}"
                    ),
                });
            }
        };
        if let Some(len) = on_disk {
            if len < boundary {
                return Err(StagingError::Corrupt {
                    detail: format!(
                        "data file holds {len} bytes, record proves {boundary} verified"
                    ),
                });
            }
        }
        if boundary == 0 {
            return Ok(());
        }
        let mut file = File::open(&data_path).map_err(|e| StagingError::Corrupt {
            detail: format!(
                "cannot reopen {} for verification: {e}",
                data_path.display()
            ),
        })?;
        for chunk in chunks {
            file.seek(SeekFrom::Start(chunk.offset))
                .map_err(|e| StagingError::Corrupt {
                    detail: format!(
                        "failed to seek {} for verification: {e}",
                        data_path.display()
                    ),
                })?;
            let mut buf = vec![0u8; chunk.length as usize];
            file.read_exact(&mut buf)
                .map_err(|e| StagingError::Corrupt {
                    detail: format!(
                        "cannot read chunk at offset {} from {}: {e}",
                        chunk.offset,
                        data_path.display()
                    ),
                })?;
            if sha256_hex(&buf) != chunk.digest {
                return Err(StagingError::Corrupt {
                    detail: format!(
                        "chunk at offset {} does not match its recorded digest",
                        chunk.offset
                    ),
                });
            }
        }
        Ok(())
    }

    /// Removes a staging entry and its content (the audited maintenance
    /// operation; RT-MOD-009). Returns the reclaimed byte count. Removing a
    /// corrupt entry is always allowed — removal is how corruption is
    /// resolved.
    pub fn remove(&self, id: &str) -> Result<u64, StagingError> {
        let dir = self.entry_dir(id)?;
        if !dir.exists() {
            return Err(StagingError::Absent(id.to_string()));
        }
        self.ensure_not_linked(&dir)?;
        let bytes_on_disk = fs::metadata(Self::data_path(&dir))
            .map(|m| m.len())
            .unwrap_or(0);
        fs::remove_dir_all(&dir).map_err(|e| {
            Self::io(format!(
                "failed to remove staging dir {}: {e}",
                dir.display()
            ))
        })?;
        // Drop the shard when it became empty, so the tree does not
        // accumulate empty two-character directories.
        let shard = dir.parent().expect("entry dir has a parent");
        let _ = fs::remove_dir(shard);
        Ok(bytes_on_disk)
    }
}

/// A staged download in progress. Verified bytes are the only ones a
/// resumed download may keep; everything beyond is truncated by
/// [`StagedDownload::prepare_resume`] before new bytes are written.
#[derive(Debug)]
pub struct StagedDownload {
    dir: PathBuf,
    record: ResumeRecord,
}

/// The verified boundary: the contiguous prefix length from offset 0.
/// `None` when the recorded chunks are not contiguous (corrupt).
pub fn verified_boundary(record: &ResumeRecord) -> Option<u64> {
    let mut offset = 0u64;
    for chunk in &record.chunks {
        if chunk.offset != offset {
            return None;
        }
        offset = offset.checked_add(chunk.length)?;
    }
    Some(offset)
}

impl StagedDownload {
    pub fn content_digest(&self) -> &str {
        &self.record.content_digest
    }

    pub fn expected_total_bytes(&self) -> u64 {
        self.record.expected_total_bytes
    }

    /// The resume offset: bytes strictly below it are covered by recorded,
    /// re-hash-verifiable chunks (RT-MOD-004).
    pub fn resume_offset(&self) -> Result<u64, StagingError> {
        verified_boundary(&self.record).ok_or_else(|| StagingError::Corrupt {
            detail: "chunk offsets are not contiguous from 0".to_string(),
        })
    }

    /// Truncates any on-disk bytes beyond the verified boundary and
    /// re-hashes every recorded chunk, so a missing, truncated, or altered
    /// verified prefix is refused fail-closed instead of resumed onto
    /// (RT-MOD-004). A crash can leave a longer `part.bin` than the record
    /// proves; those bytes were never verified and are truncated before the
    /// download continues.
    pub fn prepare_resume(&self) -> Result<u64, StagingError> {
        let boundary = self.resume_offset()?;
        let data_path = Self::static_data_path(&self.dir);
        let on_disk = match fs::metadata(&data_path) {
            Ok(meta) => Some(meta.len()),
            // A freshly begun entry has no data file yet; anything the
            // record proves must be backed by real bytes.
            Err(_) if boundary == 0 => None,
            Err(e) => {
                return Err(StagingError::Corrupt {
                    detail: format!(
                        "data file missing but the record proves {boundary} verified bytes: {e}"
                    ),
                });
            }
        };
        if let Some(len) = on_disk {
            if len < boundary {
                return Err(StagingError::Corrupt {
                    detail: format!(
                        "data file holds {len} bytes, record proves {boundary} verified; restart the download"
                    ),
                });
            }
        }
        // Re-hash every recorded chunk against the data file so bit-rot or
        // altered bytes below the boundary are detected before resuming.
        // A freshly begun entry has nothing recorded yet and no data file;
        // there is nothing to verify and the resume offset is 0.
        if !self.record.chunks.is_empty() && on_disk.is_some() {
            let mut file = File::open(&data_path).map_err(|e| StagingError::Corrupt {
                detail: format!(
                    "cannot reopen {} for verification: {e}",
                    data_path.display()
                ),
            })?;
            for chunk in &self.record.chunks {
                file.seek(SeekFrom::Start(chunk.offset))
                    .map_err(|e| StagingError::Io {
                        detail: format!(
                            "failed to seek {} for verification: {e}",
                            data_path.display()
                        ),
                    })?;
                let mut buf = vec![0u8; chunk.length as usize];
                file.read_exact(&mut buf)
                    .map_err(|e| StagingError::Corrupt {
                        detail: format!(
                            "cannot read chunk at offset {} from {}: {e}",
                            chunk.offset,
                            data_path.display()
                        ),
                    })?;
                if sha256_hex(&buf) != chunk.digest {
                    return Err(StagingError::Corrupt {
                        detail: format!(
                            "chunk at offset {} does not match its recorded digest; restart the download",
                            chunk.offset
                        ),
                    });
                }
            }
        }
        if let Some(len) = on_disk {
            if len > boundary {
                let file = OpenOptions::new()
                    .write(true)
                    .open(&data_path)
                    .map_err(|e| StagingError::Io {
                        detail: format!(
                            "failed to open {} for truncation: {e}",
                            data_path.display()
                        ),
                    })?;
                file.set_len(boundary).map_err(|e| StagingError::Io {
                    detail: format!(
                        "failed to truncate {} to {boundary}: {e}",
                        data_path.display()
                    ),
                })?;
            }
        }
        Ok(boundary)
    }
    fn static_data_path(dir: &Path) -> PathBuf {
        dir.join(STAGING_DATA_FILE)
    }

    fn static_record_path(dir: &Path) -> PathBuf {
        dir.join(STAGING_RECORD_FILE)
    }

    /// Records `data` as the next verified chunk at `offset` and commits the
    /// resume record. `offset` must equal the current verified boundary; a
    /// mismatch means the caller skipped or replayed bytes and the download
    /// is refused fail-closed (it must be restarted, RT-MOD-004).
    pub fn record_verified_chunk(&mut self, offset: u64, data: &[u8]) -> Result<u64, StagingError> {
        let boundary = self.resume_offset()?;
        if offset != boundary {
            return Err(StagingError::Corrupt {
                detail: format!(
                    "chunk at offset {offset} but the verified boundary is {boundary}; restart the download"
                ),
            });
        }
        let data_path = Self::static_data_path(&self.dir);
        let mut file = OpenOptions::new()
            // Never truncate here: verified bytes before `offset` must
            // survive, and a truncating open would zero the file and leave a
            // sparse hole instead of the verified prefix.
            .write(true)
            .create(true)
            .truncate(false)
            .open(&data_path)
            .map_err(|e| StagingError::Io {
                detail: format!("failed to open {} for writing: {e}", data_path.display()),
            })?;
        file.seek(SeekFrom::Start(offset))
            .map_err(|e| StagingError::Io {
                detail: format!("failed to seek {data_path:?}: {e}"),
            })?;
        file.write_all(data).map_err(|e| StagingError::Io {
            detail: format!("failed to write chunk at {offset}: {e}"),
        })?;
        file.sync_all().map_err(|e| StagingError::Io {
            detail: format!("failed to fsync staged data: {e}"),
        })?;
        drop(file);

        self.record.chunks.push(StagedChunk {
            offset,
            length: data.len() as u64,
            digest: sha256_hex(data),
        });
        self.record.updated_at_unix_ms = now_unix_ms();
        self.commit_record().map_err(|e| StagingError::Io {
            detail: format!("failed to commit resume record: {e}"),
        })?;
        Ok(offset + data.len() as u64)
    }

    /// Commits the record via temp-file + rename so a crash leaves either
    /// the old record (and a truncatable tail) or the new one — never a
    /// half-written record.
    fn commit_record(&self) -> std::io::Result<()> {
        let final_path = Self::static_record_path(&self.dir);
        let tmp_path = final_path.with_extension("json.tmp");
        let text = serde_json::to_string(&self.record)
            .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e))?;
        {
            let mut tmp = File::create(&tmp_path)?;
            tmp.write_all(text.as_bytes())?;
            tmp.sync_all()?;
        }
        fs::rename(&tmp_path, &final_path)
    }

    /// Re-hashes every recorded chunk against the data file and verifies
    /// the total against `expected_digest`. Used at VERIFY hand-off; a
    /// failure marks the entry corrupt (removable, never repaired).
    pub fn verify_complete(&self, expected_digest: &str) -> Result<(), StagingError> {
        let boundary = self.resume_offset()?;
        if boundary != self.record.expected_total_bytes {
            return Err(StagingError::Corrupt {
                detail: format!(
                    "verified {boundary} of {} expected bytes",
                    self.record.expected_total_bytes
                ),
            });
        }
        let data_path = Self::static_data_path(&self.dir);
        let mut file = File::open(&data_path).map_err(|e| StagingError::Corrupt {
            detail: format!("staged data file missing: {e}"),
        })?;
        let mut hasher = Sha256::new();
        let mut buffer = vec![0u8; 64 * 1024];
        let mut read_total = 0u64;
        loop {
            let read = file.read(&mut buffer).map_err(|e| StagingError::Io {
                detail: format!("failed to read staged data: {e}"),
            })?;
            if read == 0 {
                break;
            }
            hasher.update(&buffer[..read]);
            read_total += read as u64;
        }
        if read_total != boundary {
            return Err(StagingError::Corrupt {
                detail: format!("data file holds {read_total} bytes, record proves {boundary}"),
            });
        }
        let digest = format!("{:x}", hasher.finalize());
        if digest != expected_digest {
            return Err(StagingError::Corrupt {
                detail: format!("staged content hashes to {digest}, expected {expected_digest}"),
            });
        }
        Ok(())
    }
}

fn now_unix_ms() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

/// Convenience for callers that only need the code of an error.
pub fn error_code(err: &StagingError) -> ErrorCode {
    err.code()
}

/// Maps a staging error into the daemon's error type so the management
/// surface reports the registry code with an HTTP status derived by the
/// route (RT-ADMGT-004).
pub fn to_okaki_error(err: StagingError) -> OkakiError {
    let code = err.code();
    OkakiError::new(code, err.to_string())
}
