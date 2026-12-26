//! M8 VERIFY + REGISTER: the atomic model-registration commit point
//! (PR-060; RT-MOD-005/006/011, AC-011, design §8 steps 4–5).
//!
//! VERIFY hashes every acquired file with SHA-256 and compares it against
//! the ready manifest; REGISTER is the single atomic commit point — a
//! SQLite transaction plus a filesystem directory rename — after which the
//! model becomes `READY` with its full manifest (source URL, immutable
//! revision, per-file digests, format, quantization, tokenizer identity,
//! chat-template identity, license metadata, acquisition time, tool
//! version). A crash anywhere before the commit can never expose a partial
//! model: an uncommitted transaction rolls back and the prepared files stay
//! in an invisible `.tmp-*` directory that the age-limited sweep removes.
//!
//! The crate is transport-free (no HTTP, no downloader): it consumes an
//! already-staged directory and a validated manifest, so the M8 acquisition
//! orchestrator can wire it without dragging in transport dependencies.
//!
//! The registry also owns the **registration-time model summary cache**
//! (design §3.1, §16 OD-7): the engine's full-parse owner reports the
//! immutable model geometry once, the cache stores it under the registered
//! model ID, and admission dry runs read it by indexed lookup so the
//! NFR-P-007 budget (≤10 s for an indexed local manifest) is reachable
//! without re-parsing the GGUF at admission time (RT-ADM-002).

use std::collections::BTreeSet;
use std::fs;
use std::io::Read;
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};

use errors::{codes, ErrorCode};
use rusqlite::{params, Connection};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

/// Maximum accepted length of a model ID (single path component).
pub const MODEL_ID_MAX_LEN: usize = 128;

/// Upper bound for a management alias (RT-ADMGT-002); the alias is a registry
/// key, not a path, so no further character restriction applies.
pub const ALIAS_MAX_LEN: usize = 128;

/// Maximum accepted length of the summary architecture name (RT-ADM-002).
pub const MODEL_SUMMARY_ARCH_MAX_LEN: usize = 128;

/// One verified file entry of a ready manifest (RT-MOD-011).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ManifestFile {
    /// Path relative to the model directory, `/`-separated, never `..`.
    pub relative_path: String,
    /// Lowercase hex SHA-256 of the file content.
    pub sha256: String,
    /// Expected size in bytes.
    pub bytes: u64,
}

/// The READY manifest recorded at registration (RT-MOD-011).
///
/// Every field is required except `quantization`; the manifest digest is
/// the SHA-256 of the canonical JSON serialization of this struct, so field
/// order is part of the identity and the struct must not be reordered
/// casually.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ReadyManifest {
    /// Registry ID; also the final directory name under the models root.
    pub model_id: String,
    /// Source reference as acquired (`hf:<repo>@<rev>`, `url:...`, `local:...`).
    pub source_url: String,
    /// The immutable revision the acquisition resolved to (RT-MOD-001).
    pub immutable_revision: String,
    /// All model files with their digests (RT-MOD-005/011).
    pub files: Vec<ManifestFile>,
    /// Container format, e.g. `gguf`.
    pub format: String,
    /// Quantization label, if the format carries one.
    pub quantization: Option<String>,
    /// Tokenizer identity (pre-tokenizer identity is part of it, OD-11).
    pub tokenizer_identity: String,
    /// Chat-template identity digest (OD-7/OD-9).
    pub chat_template_identity: String,
    /// License metadata as reviewed at acquisition (RT-MOD-002).
    pub license_metadata: String,
    /// Acquisition completion time, unix milliseconds.
    pub acquired_at_unix_ms: u64,
    /// Version of the okaki tooling that produced this registration.
    pub tool_version: String,
}

/// A model row as stored in the registry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RegisteredModel {
    pub model_id: String,
    pub manifest: ReadyManifest,
    pub manifest_digest: String,
    pub registered_at_unix_ms: u64,
}

/// The immutable model geometry the engine's full-parse owner reports once
/// and the registry caches at registration time (design §3.1, §16 OD-7;
/// RT-ADM-002). These are the admission planner's model-derived inputs that
/// the ready manifest does not carry; KV-bytes-per-slot is deliberately
/// *not* part of the summary because it depends on the selected runtime
/// policy and is computed admission-side.
///
/// Like the manifest, the summary digest is the SHA-256 of the canonical
/// JSON serialization, so field order is part of the identity.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ModelSummary {
    /// Architecture family reported by the parse, e.g. `llama`.
    pub architecture: String,
    /// Number of transformer blocks (layers).
    pub block_count: u32,
    /// Embedding dimension.
    pub embedding_length: u32,
    /// Vocabulary size.
    pub vocabulary_size: u32,
    /// Trained context length in tokens.
    pub context_length: u32,
    /// Weight bytes in the transformer blocks.
    pub per_layer_weight_bytes: u64,
    /// Weight bytes outside the blocks (embeddings, output head, ...);
    /// zero is legitimate for purely block-weighted layouts.
    pub non_layer_weight_bytes: u64,
}

/// A cached summary row as stored in the registry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CachedSummary {
    /// The registered (canonical) model ID this summary belongs to.
    pub model_id: String,
    pub summary: ModelSummary,
    pub summary_digest: String,
    pub cached_at_unix_ms: u64,
}

/// Fail-closed registration errors; each maps to a registry code.
#[derive(Clone, Debug, PartialEq, Eq, thiserror::Error)]
pub enum RegistrationError {
    /// The manifest is incomplete, internally inconsistent, or carries a
    /// path/ID that could escape the models root (RT-MOD-011, SEC-007).
    #[error("manifest rejected: {detail}")]
    ManifestInvalid { detail: String },
    /// A manifest file is not present in the staged directory (RT-MOD-005).
    #[error("manifest file absent from staged directory: {detail}")]
    FileAbsent { detail: String },
    /// A staged file's SHA-256 or size does not match the manifest
    /// (RT-MOD-005). Never repaired in place; re-acquire instead.
    #[error("digest verification failed: {detail}")]
    DigestMismatch { detail: String },
    /// The model ID is already `READY` with a different manifest.
    #[error("model {model_id} is already registered with a different manifest")]
    Conflict { model_id: String },
    /// A management operation named a model ID the registry does not hold as
    /// `READY` (RT-ADMGT-002): only registry rows are operable.
    #[error("model {model_id} is not registered READY")]
    NotFound { model_id: String },
    /// The engine-reported model summary is malformed, or was presented for
    /// a model ID that is not registered READY (RT-ADM-002, OD-7).
    #[error("model summary rejected: {detail}")]
    SummaryInvalid { detail: String },
    /// A different summary is already cached for the model ID; model
    /// geometry is immutable per registered model, so re-acquire instead.
    #[error("model {model_id} already has a cached summary with different geometry")]
    SummaryConflict { model_id: String },
    /// A storage failure (filesystem or SQLite) aborted the commit.
    #[error("registration storage failure: {detail}")]
    Io { detail: String },
}

impl RegistrationError {
    /// The stable registry code for this error (design §5.1).
    pub fn code(&self) -> ErrorCode {
        match self {
            RegistrationError::ManifestInvalid { .. } => {
                ErrorCode(codes::OKK_MDL_REG_MANIFEST_INVALID)
            }
            RegistrationError::FileAbsent { .. } => ErrorCode(codes::OKK_MDL_REG_FILE_ABSENT),
            RegistrationError::DigestMismatch { .. } => {
                ErrorCode(codes::OKK_MDL_REG_DIGEST_MISMATCH)
            }
            RegistrationError::Conflict { .. } => ErrorCode(codes::OKK_MDL_REG_CONFLICT),
            RegistrationError::NotFound { .. } => ErrorCode(codes::OKK_MDL_REG_NOT_FOUND),
            RegistrationError::SummaryInvalid { .. } => ErrorCode(codes::OKK_MDL_SUMMARY_INVALID),
            // Same failure class as a manifest conflict: an immutable ID is
            // already held with different content, so it reuses the
            // registry conflict code instead of adding a near-duplicate.
            RegistrationError::SummaryConflict { .. } => ErrorCode(codes::OKK_MDL_REG_CONFLICT),
            RegistrationError::Io { .. } => ErrorCode(codes::OKK_MDL_REG_IO),
        }
    }
}

/// Canonical-JSON SHA-256 of a manifest; the registry identity digest.
pub fn manifest_digest(manifest: &ReadyManifest) -> Result<String, RegistrationError> {
    let text = serde_json::to_string(manifest).map_err(|e| RegistrationError::Io {
        detail: format!("manifest is not serializable: {e}"),
    })?;
    let mut hasher = Sha256::new();
    hasher.update(text.as_bytes());
    Ok(format!("{:x}", hasher.finalize()))
}

fn now_unix_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

/// Canonical-JSON SHA-256 of a model summary (same identity scheme as
/// [`manifest_digest`]).
pub fn summary_digest(summary: &ModelSummary) -> Result<String, RegistrationError> {
    let text = serde_json::to_string(summary).map_err(|e| RegistrationError::Io {
        detail: format!("summary is not serializable: {e}"),
    })?;
    let mut hasher = Sha256::new();
    hasher.update(text.as_bytes());
    Ok(format!("{:x}", hasher.finalize()))
}

/// Validates a model summary's shape (RT-ADM-002). The cache fails closed:
/// a summary with missing or zeroed geometry would silently poison the
/// admission planner's inputs, so nothing questionable is ever stored.
pub fn validate_summary(summary: &ModelSummary) -> Result<(), RegistrationError> {
    let invalid = |detail: String| RegistrationError::SummaryInvalid { detail };

    if summary.architecture.is_empty() || summary.architecture.len() > MODEL_SUMMARY_ARCH_MAX_LEN {
        return Err(invalid(format!(
            "architecture must be 1..{MODEL_SUMMARY_ARCH_MAX_LEN} characters"
        )));
    }
    for (field, value) in [
        ("block_count", summary.block_count),
        ("embedding_length", summary.embedding_length),
        ("vocabulary_size", summary.vocabulary_size),
        ("context_length", summary.context_length),
    ] {
        if value == 0 {
            return Err(invalid(format!("{field} must be positive")));
        }
    }
    if summary.per_layer_weight_bytes == 0 {
        return Err(invalid(
            "per_layer_weight_bytes must be positive for a real model layout".to_string(),
        ));
    }
    Ok(())
}

fn is_hex_digest(value: &str) -> bool {
    value.len() == 64
        && value
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

/// Validates a manifest's shape, completeness, and path safety (RT-MOD-011,
/// SEC-007). Registration never trusts an unvalidated manifest.
pub fn validate_manifest(manifest: &ReadyManifest) -> Result<(), RegistrationError> {
    let invalid = |detail: String| RegistrationError::ManifestInvalid { detail };

    if manifest.model_id.is_empty() || manifest.model_id.len() > MODEL_ID_MAX_LEN {
        return Err(invalid(format!(
            "model_id must be 1..{MODEL_ID_MAX_LEN} characters"
        )));
    }
    if !manifest
        .model_id
        .chars()
        .all(|c| c.is_ascii_alphanumeric() || c == '.' || c == '_' || c == '-')
    {
        return Err(invalid(
            "model_id may only contain [A-Za-z0-9._-]; path separators and spaces are refused"
                .to_string(),
        ));
    }
    if manifest.model_id.starts_with('.') || manifest.model_id.contains("..") {
        return Err(invalid(
            "model_id may not start with '.' or contain '..'".to_string(),
        ));
    }
    if manifest.source_url.is_empty() {
        return Err(invalid("source_url is required".to_string()));
    }
    if manifest.immutable_revision.is_empty() {
        return Err(invalid(
            "immutable_revision is required (RT-MOD-001)".to_string(),
        ));
    }
    if manifest.files.is_empty() {
        return Err(invalid("at least one file is required".to_string()));
    }
    let mut seen_paths = BTreeSet::new();
    for file in &manifest.files {
        let path = &file.relative_path;
        if path.is_empty() {
            return Err(invalid("file entries need a relative_path".to_string()));
        }
        if path.starts_with('/')
            || path.starts_with('\\')
            || path.contains('\\')
            || path.split('/').any(|part| part == ".." || part.is_empty())
            || path.contains(':')
        {
            return Err(invalid(format!(
                "file path '{path}' must be a relative '/'-separated path without '..' or drives"
            )));
        }
        if !seen_paths.insert(path.clone()) {
            return Err(invalid(format!("duplicate file entry '{path}'")));
        }
        if !is_hex_digest(&file.sha256) {
            return Err(invalid(format!(
                "file '{path}' carries a non-SHA-256 digest '{}'",
                file.sha256
            )));
        }
    }
    if manifest.format.is_empty() {
        return Err(invalid("format is required".to_string()));
    }
    if manifest.tokenizer_identity.is_empty() {
        return Err(invalid(
            "tokenizer_identity is required (RT-MOD-011)".to_string(),
        ));
    }
    if manifest.chat_template_identity.is_empty() {
        return Err(invalid(
            "chat_template_identity is required (RT-MOD-011)".to_string(),
        ));
    }
    if manifest.license_metadata.is_empty() {
        return Err(invalid(
            "license_metadata is required (RT-MOD-002/011)".to_string(),
        ));
    }
    if manifest.tool_version.is_empty() {
        return Err(invalid("tool_version is required (RT-MOD-011)".to_string()));
    }
    Ok(())
}

fn sha256_file(path: &Path) -> Result<(String, u64), RegistrationError> {
    let mut file = fs::File::open(path).map_err(|e| RegistrationError::Io {
        detail: format!("cannot open {}: {e}", path.display()),
    })?;
    let mut hasher = Sha256::new();
    let mut buffer = vec![0u8; 64 * 1024];
    let mut total = 0u64;
    loop {
        let read = file.read(&mut buffer).map_err(|e| RegistrationError::Io {
            detail: format!("failed to read {}: {e}", path.display()),
        })?;
        if read == 0 {
            break;
        }
        hasher.update(&buffer[..read]);
        total += read as u64;
    }
    Ok((format!("{:x}", hasher.finalize()), total))
}

/// Copies `source` to `target` through a freshly created, writable
/// destination handle and flushes that handle before returning (durability,
/// RT-MOD-006): hashing reads back through the page cache and proves nothing
/// about power-loss durability. Copying through the handle — instead of
/// `fs::copy` followed by reopening the copy — keeps a read-only staged file
/// (mode 0444) registrable: the destination is created writable regardless
/// of the source's permissions, and the sync never needs write access to a
/// permission-restricted path.
fn copy_file_synced(source: &Path, target: &Path) -> Result<(), RegistrationError> {
    let mut reader = fs::File::open(source).map_err(|e| RegistrationError::Io {
        detail: format!("cannot open {}: {e}", source.display()),
    })?;
    let mut writer = fs::OpenOptions::new()
        .write(true)
        .create(true)
        .truncate(true)
        .open(target)
        .map_err(|e| RegistrationError::Io {
            detail: format!("cannot create {}: {e}", target.display()),
        })?;
    std::io::copy(&mut reader, &mut writer).map_err(|e| RegistrationError::Io {
        detail: format!(
            "cannot copy {} into {}: {e}",
            source.display(),
            target.display()
        ),
    })?;
    writer.sync_all().map_err(|e| RegistrationError::Io {
        detail: format!("cannot sync {}: {e}", target.display()),
    })?;
    drop(writer);
    // Preserve the staged file's permission bits on the copy, matching the
    // behaviour `fs::copy` provided, applied through the path after the
    // durable sync (never by reopening the copy in write mode).
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if let Ok(metadata) = fs::metadata(source) {
            let _ = fs::set_permissions(
                target,
                std::fs::Permissions::from_mode(metadata.permissions().mode()),
            );
        }
    }
    Ok(())
}

/// Best-effort durability for the directory entries in `dir` (POSIX only;
/// Windows has no portable directory-fsync primitive).
fn sync_dir_entries(dir: &Path) {
    #[cfg(unix)]
    {
        if let Ok(handle) = fs::File::open(dir) {
            let _ = handle.sync_all();
        }
    }
    #[cfg(not(unix))]
    {
        let _ = dir;
    }
}

/// Refuses any symlink component between `root` and `path` (SEC-007):
/// verification and removal must never follow a link that escapes the
/// directory being operated on.
fn ensure_no_symlink(root: &Path, path: &Path) -> Result<(), RegistrationError> {
    let mut current = path.to_path_buf();
    loop {
        let meta = fs::symlink_metadata(&current).map_err(|e| RegistrationError::Io {
            detail: format!("cannot inspect {}: {e}", current.display()),
        })?;
        if meta.file_type().is_symlink() {
            return Err(RegistrationError::Io {
                detail: format!(
                    "refusing symlinked path {} (SEC-007 containment)",
                    current.display()
                ),
            });
        }
        if current == root || !current.pop() {
            break;
        }
    }
    Ok(())
}

/// Hashes every manifest file under `dir` and compares size + SHA-256,
/// refusing symlinked paths on the way (SEC-007). Used both for the temp
/// dir after copying and for reconciling an orphaned final directory.
fn verify_files(manifest: &ReadyManifest, dir: &Path) -> Result<(), RegistrationError> {
    for file in &manifest.files {
        let target = dir.join(&file.relative_path);
        ensure_no_symlink(dir, &target)?;
        if !target.is_file() {
            return Err(RegistrationError::FileAbsent {
                detail: format!("{} (expected {} bytes)", file.relative_path, file.bytes),
            });
        }
        let (actual_digest, actual_bytes) = sha256_file(&target)?;
        if actual_bytes != file.bytes || actual_digest != file.sha256 {
            return Err(RegistrationError::DigestMismatch {
                detail: format!(
                    "{}: content is {actual_bytes} bytes hashing to {actual_digest}, \
                     manifest expects {} bytes hashing to {}",
                    file.relative_path, file.bytes, file.sha256
                ),
            });
        }
    }
    Ok(())
}

/// SQLite-backed model registry holding exactly the `READY` manifests
/// (design §3.1 `registry`). Any model absent from this store is not
/// registered, whatever the filesystem happens to hold.
pub struct ModelRegistry {
    connection: Connection,
}

impl ModelRegistry {
    /// Opens (creating the schema if needed) the registry at `path`.
    pub fn open(path: impl AsRef<Path>) -> Result<Self, RegistrationError> {
        let connection = Connection::open(path).map_err(|e| RegistrationError::Io {
            detail: format!("cannot open registry database: {e}"),
        })?;
        Self::initialize(connection)
    }

    /// In-memory registry for tests and dry evaluation.
    pub fn open_in_memory() -> Self {
        Self::initialize(Connection::open_in_memory().expect("in-memory database"))
            .expect("in-memory schema always initializes")
    }

    fn initialize(connection: Connection) -> Result<Self, RegistrationError> {
        connection
            .execute_batch(
                "CREATE TABLE IF NOT EXISTS models (
                    -- COLLATE NOCASE: two IDs differing only in case would
                    -- name the same directory on case-insensitive filesystems
                    -- (Windows/macOS), so the registry keeps one canonical row
                    -- per directory instead of case-alias READY rows.
                    model_id TEXT PRIMARY KEY COLLATE NOCASE,
                    manifest_json TEXT NOT NULL,
                    manifest_digest TEXT NOT NULL,
                    registered_at_unix_ms INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS model_summaries (
                    -- COLLATE NOCASE mirrors the models table so a summary
                    -- lookup can never diverge from the canonical READY row.
                    model_id TEXT PRIMARY KEY COLLATE NOCASE,
                    summary_json TEXT NOT NULL,
                    summary_digest TEXT NOT NULL,
                    cached_at_unix_ms INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS aliases (
                    alias TEXT PRIMARY KEY,
                    -- COLLATE NOCASE mirrors the models table so an alias can
                    -- never point at a row the case-insensitive registry
                    -- lookup would refuse.
                    model_id TEXT NOT NULL COLLATE NOCASE REFERENCES models(model_id)
                );",
            )
            .map_err(|e| RegistrationError::Io {
                detail: format!("cannot initialize registry schema: {e}"),
            })?;
        Ok(Self { connection })
    }

    /// The stored row for `model_id`, if any.
    pub fn get(&self, model_id: &str) -> Result<Option<RegisteredModel>, RegistrationError> {
        let mut statement = self
            .connection
            .prepare(
                "SELECT model_id, manifest_json, manifest_digest, registered_at_unix_ms \
                 FROM models WHERE model_id = ?1",
            )
            .map_err(Self::statement_error)?;
        let mut rows = statement
            .query_map([model_id], |row| {
                Ok((
                    row.get::<_, String>(0)?,
                    row.get::<_, String>(1)?,
                    row.get::<_, String>(2)?,
                    row.get::<_, i64>(3)?,
                ))
            })
            .map_err(Self::statement_error)?;
        let Some(row) = rows.next() else {
            return Ok(None);
        };
        let (stored_id, json, digest, registered_at) = row.map_err(Self::statement_error)?;
        let manifest: ReadyManifest =
            serde_json::from_str(&json).map_err(|e| RegistrationError::Io {
                detail: format!("stored manifest for {model_id} is unreadable: {e}"),
            })?;
        Ok(Some(RegisteredModel {
            // The stored (canonical) ID: the case-insensitive lookup may
            // have matched a row whose ID differs only in case.
            model_id: stored_id,
            manifest,
            manifest_digest: digest,
            registered_at_unix_ms: registered_at.max(0) as u64,
        }))
    }

    /// All registered models, ordered by model ID.
    pub fn list(&self) -> Result<Vec<RegisteredModel>, RegistrationError> {
        let mut statement = self
            .connection
            .prepare(
                "SELECT model_id, manifest_json, manifest_digest, registered_at_unix_ms \
                 FROM models ORDER BY model_id",
            )
            .map_err(Self::statement_error)?;
        let rows = statement
            .query_map([], |row| {
                Ok((
                    row.get::<_, String>(0)?,
                    row.get::<_, String>(1)?,
                    row.get::<_, String>(2)?,
                    row.get::<_, i64>(3)?,
                ))
            })
            .map_err(Self::statement_error)?;
        let mut models = Vec::new();
        for row in rows {
            let (model_id, json, digest, registered_at) = row.map_err(Self::statement_error)?;
            let manifest: ReadyManifest =
                serde_json::from_str(&json).map_err(|e| RegistrationError::Io {
                    detail: format!("stored manifest for {model_id} is unreadable: {e}"),
                })?;
            models.push(RegisteredModel {
                model_id,
                manifest,
                manifest_digest: digest,
                registered_at_unix_ms: registered_at.max(0) as u64,
            });
        }
        Ok(models)
    }

    /// The cached model summary for `model_id`, if any. This is the indexed
    /// read the admission dry run performs (RT-ADM-002, NFR-P-007): a
    /// primary-key lookup that never re-parses model files.
    pub fn summary(&self, model_id: &str) -> Result<Option<CachedSummary>, RegistrationError> {
        let mut statement = self
            .connection
            .prepare(
                "SELECT model_id, summary_json, summary_digest, cached_at_unix_ms \
                 FROM model_summaries WHERE model_id = ?1",
            )
            .map_err(Self::statement_error)?;
        let mut rows = statement
            .query_map([model_id], |row| {
                Ok((
                    row.get::<_, String>(0)?,
                    row.get::<_, String>(1)?,
                    row.get::<_, String>(2)?,
                    row.get::<_, i64>(3)?,
                ))
            })
            .map_err(Self::statement_error)?;
        let Some(row) = rows.next() else {
            return Ok(None);
        };
        let (stored_id, json, digest, cached_at) = row.map_err(Self::statement_error)?;
        let summary: ModelSummary =
            serde_json::from_str(&json).map_err(|e| RegistrationError::Io {
                detail: format!("stored summary for {model_id} is unreadable: {e}"),
            })?;
        Ok(Some(CachedSummary {
            model_id: stored_id,
            summary,
            summary_digest: digest,
            cached_at_unix_ms: cached_at.max(0) as u64,
        }))
    }

    /// Caches the engine-reported model summary for a registered model
    /// (design §3.1, §16 OD-7; RT-ADM-002).
    ///
    /// Fail-closed: the summary is validated first, and the model must
    /// already be registered `READY` — the cache never holds orphaned
    /// entries. Caching an identical summary again is idempotent; a
    /// *different* summary for the same ID is a
    /// [`RegistrationError::SummaryConflict`], because model geometry is
    /// immutable per registered model (re-acquire under a new ID instead).
    pub fn put_summary(
        &self,
        model_id: &str,
        summary: &ModelSummary,
    ) -> Result<CachedSummary, RegistrationError> {
        validate_summary(summary)?;
        let digest = summary_digest(summary)?;

        let Some(registered) = self.get(model_id)? else {
            return Err(RegistrationError::SummaryInvalid {
                detail: format!(
                    "model '{model_id}' is not registered READY; \
                     the summary cache only stores entries for registered models"
                ),
            });
        };

        if let Some(existing) = self.summary(&registered.model_id)? {
            if existing.summary_digest == digest {
                return Ok(existing);
            }
            return Err(RegistrationError::SummaryConflict {
                model_id: registered.model_id,
            });
        }

        let now = now_unix_ms();
        let json = serde_json::to_string(summary).map_err(|e| RegistrationError::Io {
            detail: format!("summary is not serializable: {e}"),
        })?;
        self.connection
            .execute(
                "INSERT INTO model_summaries (model_id, summary_json, summary_digest, \
                 cached_at_unix_ms) VALUES (?1, ?2, ?3, ?4)",
                params![registered.model_id, json, digest, now as i64],
            )
            .map_err(Self::statement_error)?;
        Ok(CachedSummary {
            model_id: registered.model_id,
            summary: summary.clone(),
            summary_digest: digest,
            cached_at_unix_ms: now,
        })
    }

    /// VERIFY + REGISTER (design §8 steps 4–5, RT-MOD-005/006/011, AC-011).
    ///
    /// 1. Validates the manifest (fail-closed).
    /// 2. Copies every file from `staged_dir` into an invisible
    ///    `.tmp-*` directory under `models_root`.
    /// 3. VERIFY: hashes each copied file and compares size + SHA-256
    ///    against the manifest.
    /// 4. REGISTER: one SQLite transaction inserts the `READY` row while a
    ///    directory rename moves the prepared files into place; either
    ///    failure rolls the transaction back and removes the prepared
    ///    directory — but only while no registry row has adopted it, so a
    ///    concurrent reconciliation of the same directory can never end
    ///    READY on bytes a failed publisher is deleting. A crash before the
    ///    commit therefore never exposes a partial model.
    ///
    /// Re-registering the same manifest for the same ID is idempotent; the
    /// same ID with different content is a [`RegistrationError::Conflict`].
    /// Model IDs are unique case-insensitively: two IDs differing only in
    /// case name the same directory on case-insensitive filesystems, so the
    /// variant is refused rather than aliased (fail closed).
    pub fn register(
        &self,
        manifest: &ReadyManifest,
        staged_dir: &Path,
        models_root: &Path,
    ) -> Result<RegisteredModel, RegistrationError> {
        validate_manifest(manifest)?;
        let digest = manifest_digest(manifest)?;

        if let Some(existing) = self.get(&manifest.model_id)? {
            if existing.manifest_digest == digest {
                return Ok(existing);
            }
            return Err(RegistrationError::Conflict {
                model_id: manifest.model_id.clone(),
            });
        }

        fs::create_dir_all(models_root).map_err(|e| RegistrationError::Io {
            detail: format!("cannot create models root {}: {e}", models_root.display()),
        })?;
        // The final directory must not exist: an unregistered directory
        // squatting on the model ID is an inconsistent state, and some
        // platforms let a rename silently land inside it. Refuse before any
        // bytes are copied (fail closed, AC-011). The single exception is a
        // publish interrupted between the rename and the COMMIT: its bytes
        // are exactly the verified content, so re-verifying the directory
        // and completing the row makes the retry converge instead of
        // wedging permanently (AC-011 recoverability).
        let final_dir = models_root.join(&manifest.model_id);
        if final_dir.exists() {
            if verify_files(manifest, &final_dir).is_ok() {
                // Durability (RT-MOD-006): an interrupted publisher synced
                // the file bytes before the rename but may have died before
                // the parent-directory sync made the name itself durable.
                // Flush the directory entries before committing the
                // recovered row — the same durability step the normal
                // publish path takes after its rename.
                sync_dir_entries(models_root);
                let registered_at = now_unix_ms();
                self.commit_recovered_row(manifest, &digest, registered_at, &final_dir)?;
                return Ok(RegisteredModel {
                    model_id: manifest.model_id.clone(),
                    manifest: manifest.clone(),
                    manifest_digest: digest.to_string(),
                    registered_at_unix_ms: registered_at,
                });
            }
            return Err(RegistrationError::Io {
                detail: format!(
                    "target {} already exists but {} is not registered",
                    final_dir.display(),
                    manifest.model_id
                ),
            });
        }
        let temp_dir = models_root.join(format!(".tmp-{}-{}", manifest.model_id, now_unix_ms()));
        fs::create_dir_all(&temp_dir).map_err(|e| RegistrationError::Io {
            detail: format!("cannot create temp dir {}: {e}", temp_dir.display()),
        })?;

        let result = self
            .copy_and_verify(manifest, staged_dir, &temp_dir)
            .and_then(|()| self.commit(manifest, &digest, &temp_dir, models_root));
        if result.is_err() {
            let _ = fs::remove_dir_all(&temp_dir);
        }
        result
    }

    /// Copies the staged files into the temp dir, then re-hashes every copy
    /// against the manifest (VERIFY over the bytes that will be committed).
    fn copy_and_verify(
        &self,
        manifest: &ReadyManifest,
        staged_dir: &Path,
        temp_dir: &Path,
    ) -> Result<(), RegistrationError> {
        for file in &manifest.files {
            let source = staged_dir.join(&file.relative_path);
            let target = temp_dir.join(&file.relative_path);
            if !source.is_file() {
                return Err(RegistrationError::FileAbsent {
                    detail: format!("{} (expected {} bytes)", file.relative_path, file.bytes),
                });
            }
            // SEC-007: a staged file reached through a symlink could point
            // outside the staging area; refuse instead of following it.
            ensure_no_symlink(staged_dir, &source)?;
            if let Some(parent) = target.parent() {
                fs::create_dir_all(parent).map_err(|e| RegistrationError::Io {
                    detail: format!("cannot create {}: {e}", parent.display()),
                })?;
            }
            // Durability (RT-MOD-006): copy through a writable destination
            // handle and flush it to stable storage before the READY row can
            // commit; the hash below reads back through the page cache and
            // proves nothing about power loss. Copying through the handle
            // (instead of `fs::copy` plus a write-mode reopen) keeps a
            // read-only staged file registrable.
            copy_file_synced(&source, &target)?;
        }
        verify_files(manifest, temp_dir)
    }

    /// Records the READY row for a final directory that `register` proved
    /// re-verifies exactly (orphan reconciliation after an interrupted
    /// commit). The directory and its manifest are re-checked *under the
    /// write lock*: a publisher whose COMMIT just failed removes its
    /// published directory only while no row has adopted it, and this row
    /// can only commit while holding that same lock, so a failed publisher
    /// can never delete a directory this recovery has already adopted. The
    /// row write is transactional and rolls back explicitly on failure.
    fn commit_recovered_row(
        &self,
        manifest: &ReadyManifest,
        digest: &str,
        registered_at: u64,
        final_dir: &Path,
    ) -> Result<(), RegistrationError> {
        let manifest_json = serde_json::to_string(manifest).map_err(|e| RegistrationError::Io {
            detail: format!("manifest is not serializable: {e}"),
        })?;
        self.connection
            .execute("BEGIN IMMEDIATE", [])
            .map_err(Self::statement_error)?;
        // A concurrent registration may have recorded the row first; then
        // this reconciliation resolves against what was actually stored.
        let existing = match self.connection.query_row(
            "SELECT manifest_digest FROM models WHERE model_id = ?1",
            params![manifest.model_id],
            |row| row.get::<_, String>(0),
        ) {
            Ok(stored) => Some(stored),
            Err(rusqlite::Error::QueryReturnedNoRows) => None,
            Err(err) => {
                let _ = self.connection.execute("ROLLBACK", []);
                return Err(Self::statement_error(err));
            }
        };
        if let Some(stored) = existing {
            let _ = self.connection.execute("ROLLBACK", []);
            return if stored == digest {
                Ok(())
            } else {
                Err(RegistrationError::Conflict {
                    model_id: manifest.model_id.clone(),
                })
            };
        }
        // Re-check the directory under the lock (the publisher-cleanup race
        // this serialization exists for): the bytes must still verify
        // exactly before the row can commit.
        if let Err(err) = verify_files(manifest, final_dir) {
            let _ = self.connection.execute("ROLLBACK", []);
            return Err(err);
        }
        let insert = self.connection.execute(
            "INSERT INTO models (model_id, manifest_json, manifest_digest, \
             registered_at_unix_ms) VALUES (?1, ?2, ?3, ?4)",
            params![
                manifest.model_id,
                manifest_json,
                digest,
                registered_at as i64
            ],
        );
        if let Err(err) = insert {
            // A concurrent registration may have recorded the same row; the
            // retry of register() then resolves it idempotently.
            let _ = self.connection.execute("ROLLBACK", []);
            return Err(RegistrationError::Io {
                detail: format!("cannot insert registry row: {err}"),
            });
        }
        if let Err(err) = self.connection.execute("COMMIT", []) {
            let _ = self.connection.execute("ROLLBACK", []);
            return Err(RegistrationError::Io {
                detail: format!("cannot commit registration: {err}"),
            });
        }
        Ok(())
    }

    /// REGISTER: SQLite transaction + directory rename as one commit point.
    fn commit(
        &self,
        manifest: &ReadyManifest,
        digest: &str,
        temp_dir: &Path,
        models_root: &Path,
    ) -> Result<RegisteredModel, RegistrationError> {
        let registered_at = now_unix_ms();
        let manifest_json = serde_json::to_string(manifest).map_err(|e| RegistrationError::Io {
            detail: format!("manifest is not serializable: {e}"),
        })?;
        let final_dir = models_root.join(&manifest.model_id);

        self.connection
            .execute("BEGIN IMMEDIATE", [])
            .map_err(Self::statement_error)?;
        let insert = self.connection.execute(
            "INSERT INTO models (model_id, manifest_json, manifest_digest, \
             registered_at_unix_ms) VALUES (?1, ?2, ?3, ?4)",
            params![
                manifest.model_id,
                manifest_json,
                digest,
                registered_at as i64
            ],
        );
        if let Err(err) = insert {
            let _ = self.connection.execute("ROLLBACK", []);
            return Err(RegistrationError::Io {
                detail: format!("cannot insert registry row: {err}"),
            });
        }
        // Durability: the file contents were synced in copy_and_verify; make
        // the temp directory's entries durable too so the rename moves real
        // on-disk inodes (POSIX best effort).
        sync_dir_entries(temp_dir);
        // The rename is inside the transaction: a failure rolls the row back,
        // and a crash after COMMIT can only follow a completed rename, so a
        // READY row never points at a missing directory created by this call.
        // (A crash between the rename and the COMMIT leaves an orphan
        // directory, which the next register() reconciles by re-verification.)
        if let Err(err) = fs::rename(temp_dir, &final_dir) {
            let _ = self.connection.execute("ROLLBACK", []);
            return Err(RegistrationError::Io {
                detail: format!(
                    "cannot move prepared files into {} (is the target occupied?): {err}",
                    final_dir.display()
                ),
            });
        }
        sync_dir_entries(models_root);
        if let Err(err) = self.connection.execute("COMMIT", []) {
            // SQLITE_BUSY on COMMIT can leave the transaction open: roll it
            // back explicitly so no later read on this connection can see a
            // row that never committed (a false READY), then remove the
            // directory this call published so a retry starts clean — but
            // only while no row has adopted it (see release_failed_publish).
            let _ = self.connection.execute("ROLLBACK", []);
            self.release_failed_publish(&final_dir, &manifest.model_id);
            return Err(RegistrationError::Io {
                detail: format!("cannot commit registration: {err}"),
            });
        }
        Ok(RegisteredModel {
            model_id: manifest.model_id.clone(),
            manifest: manifest.clone(),
            manifest_digest: digest.to_string(),
            registered_at_unix_ms: registered_at,
        })
    }

    /// Removes a published directory whose COMMIT just failed, but only if
    /// no registry row has adopted it. The write lock is held across the
    /// deletion so a concurrent orphan reconciliation (which re-verifies and
    /// commits its row under that same lock) cannot end with a READY row
    /// pointing at a directory being deleted: either the row is visible
    /// here and the directory is kept, or the lock is taken first and the
    /// recovery's locked re-verification then fails on the removed
    /// directory. If the lock cannot be taken at all the directory is kept
    /// (fail closed): an unadopted orphan directory is reconciled or refused
    /// on the next register(), while a deleted-but-adopted one is not
    /// recoverable.
    fn release_failed_publish(&self, final_dir: &Path, model_id: &str) {
        if self.connection.execute("BEGIN IMMEDIATE", []).is_err() {
            return;
        }
        let adopted = match self.connection.query_row(
            "SELECT 1 FROM models WHERE model_id = ?1",
            params![model_id],
            |_| Ok(()),
        ) {
            Ok(()) => true,
            Err(rusqlite::Error::QueryReturnedNoRows) => false,
            // Any other error: treat the directory as adopted (keep it).
            Err(_) => true,
        };
        if !adopted {
            let _ = fs::remove_dir_all(final_dir);
        }
        let _ = self.connection.execute("ROLLBACK", []);
    }

    /// Points `alias` at a registered model, replacing any previous target
    /// (RT-ADMGT-002, RT-MOD-012; the audit of the switch is the caller's).
    /// Fails closed when the target model is not registered READY.
    pub fn set_alias(&self, alias: &str, model_id: &str) -> Result<(), RegistrationError> {
        if alias.is_empty() || alias.len() > ALIAS_MAX_LEN {
            return Err(RegistrationError::ManifestInvalid {
                detail: format!("alias must be 1..{ALIAS_MAX_LEN} characters"),
            });
        }
        if self.get(model_id)?.is_none() {
            return Err(RegistrationError::NotFound {
                model_id: model_id.to_string(),
            });
        }
        self.connection
            .execute(
                "INSERT OR REPLACE INTO aliases (alias, model_id) VALUES (?1, ?2)",
                params![alias, model_id],
            )
            .map_err(|e| RegistrationError::Io {
                detail: format!("cannot record alias {alias}: {e}"),
            })?;
        Ok(())
    }

    /// The model ID `alias` currently points at, if any.
    pub fn alias_of(&self, alias: &str) -> Result<Option<String>, RegistrationError> {
        let found = self.connection.query_row(
            "SELECT model_id FROM aliases WHERE alias = ?1",
            params![alias],
            |row| row.get::<_, String>(0),
        );
        match found {
            Ok(model_id) => Ok(Some(model_id)),
            Err(rusqlite::Error::QueryReturnedNoRows) => Ok(None),
            Err(e) => Err(RegistrationError::Io {
                detail: format!("cannot read alias {alias}: {e}"),
            }),
        }
    }

    /// All aliases pointing at `model_id`, ordered.
    pub fn aliases_for(&self, model_id: &str) -> Result<Vec<String>, RegistrationError> {
        let mut statement = self
            .connection
            .prepare("SELECT alias FROM aliases WHERE model_id = ?1 ORDER BY alias")
            .map_err(Self::statement_error)?;
        let rows = statement
            .query_map(params![model_id], |row| row.get::<_, String>(0))
            .map_err(Self::statement_error)?;
        rows.collect::<Result<Vec<_>, _>>()
            .map_err(Self::statement_error)
    }

    /// Removes the registry row for `model_id` (plus its cached summary and
    /// aliases) and the model directory under `models_root` (RT-ADMGT-002).
    /// The database rows go first in one transaction; the directory removal
    /// follows and never follows a symlink (SEC-007). Returns the removed row
    /// when there was one, `Ok(None)` when the model was not registered.
    pub fn unregister(
        &self,
        model_id: &str,
        models_root: &Path,
    ) -> Result<Option<RegisteredModel>, RegistrationError> {
        let Some(removed) = self.get(model_id)? else {
            return Ok(None);
        };
        self.connection
            .execute("BEGIN", [])
            .map_err(Self::statement_error)?;
        let result = (|| -> Result<(), RegistrationError> {
            self.connection
                .execute("DELETE FROM aliases WHERE model_id = ?1", params![model_id])
                .map_err(Self::statement_error)?;
            self.connection
                .execute(
                    "DELETE FROM model_summaries WHERE model_id = ?1",
                    params![model_id],
                )
                .map_err(Self::statement_error)?;
            self.connection
                .execute("DELETE FROM models WHERE model_id = ?1", params![model_id])
                .map_err(Self::statement_error)?;
            Ok(())
        })();
        if result.is_err() {
            let _ = self.connection.execute("ROLLBACK", []);
        }
        result?;
        self.connection
            .execute("COMMIT", [])
            .map_err(Self::statement_error)?;
        // The directory is removed after the row commit: a crash in between
        // leaves an unregistered directory, which `register` already refuses
        // and `sweep_temp` never touches (it is not `.tmp-*`), so the orphan
        // is visible to the operator instead of silently reused.
        let dir = models_root.join(&removed.model_id);
        if dir.exists() || fs::symlink_metadata(&dir).is_ok() {
            ensure_no_symlink(models_root, &dir)?;
            if dir.is_symlink() {
                fs::remove_dir(&dir).map_err(|e| RegistrationError::Io {
                    detail: format!("cannot remove symlinked model directory: {e}"),
                })?;
            } else {
                fs::remove_dir_all(&dir).map_err(|e| RegistrationError::Io {
                    detail: format!("cannot remove model directory {}: {e}", dir.display()),
                })?;
            }
        }
        Ok(Some(removed))
    }

    /// Removes `.tmp-*` directories under `models_root` whose last-modified
    /// time is older than `max_age_secs` (the age-limited cleanup half of
    /// the invisible-commit design). Returns the removed directory names.
    pub fn sweep_temp(&self, models_root: &Path, now_ms: u64, max_age_secs: u64) -> Vec<String> {
        let mut removed = Vec::new();
        let entries = match fs::read_dir(models_root) {
            Ok(entries) => entries,
            Err(_) => return removed,
        };
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            if !name.starts_with(".tmp-") {
                continue;
            }
            let path = entry.path();
            let age_exceeded = fs::metadata(&path).map_or(true, |metadata| {
                metadata
                    .modified()
                    .map(|modified| {
                        let modified_ms = modified
                            .duration_since(UNIX_EPOCH)
                            .map(|d| d.as_millis() as u64)
                            .unwrap_or(0);
                        now_ms.saturating_sub(modified_ms) >= max_age_secs.saturating_mul(1000)
                    })
                    .unwrap_or(true)
            });
            if age_exceeded && fs::remove_dir_all(&path).is_ok() {
                removed.push(name);
            }
        }
        removed
    }

    fn statement_error(err: rusqlite::Error) -> RegistrationError {
        RegistrationError::Io {
            detail: format!("registry query failed: {err}"),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn manifest_digest_is_stable_and_order_sensitive() {
        let manifest = test_manifest("m1");
        let digest = manifest_digest(&manifest).unwrap();
        assert_eq!(digest, manifest_digest(&manifest).unwrap());
        let mut reordered = manifest.clone();
        reordered.files.reverse();
        assert_ne!(digest, manifest_digest(&reordered).unwrap());
    }

    fn test_manifest(model_id: &str) -> ReadyManifest {
        ReadyManifest {
            model_id: model_id.to_string(),
            source_url: format!("hf:org/{model_id}@abc123"),
            immutable_revision: "abc123".to_string(),
            files: vec![
                ManifestFile {
                    relative_path: "model.gguf".to_string(),
                    sha256: "a".repeat(64),
                    bytes: 10,
                },
                ManifestFile {
                    relative_path: "tokenizer.json".to_string(),
                    sha256: "b".repeat(64),
                    bytes: 20,
                },
            ],
            format: "gguf".to_string(),
            quantization: Some("Q4_K_M".to_string()),
            tokenizer_identity: "tok-v1".to_string(),
            chat_template_identity: "tpl-v1".to_string(),
            license_metadata: "MIT".to_string(),
            acquired_at_unix_ms: 1_700_000_000_000,
            tool_version: "0.0.0".to_string(),
        }
    }

    #[test]
    fn validate_rejects_path_and_identity_violations() {
        let mut manifest = test_manifest("good-id");
        assert!(validate_manifest(&manifest).is_ok());

        for bad_id in ["", "with space", "../escape", ".hidden", "a/b"] {
            manifest.model_id = bad_id.to_string();
            assert!(
                validate_manifest(&manifest).is_err(),
                "id '{bad_id}' must be rejected"
            );
        }
        manifest.model_id = "good-id".to_string();

        for bad_path in ["../x", "/abs/x", "a/../b", "C:/x", "a//b", ""] {
            manifest.files[0].relative_path = bad_path.to_string();
            assert!(
                validate_manifest(&manifest).is_err(),
                "path '{bad_path}' must be rejected"
            );
        }
        manifest.files[0].relative_path = "model.gguf".to_string();

        manifest.files[0].sha256 = "A".repeat(64); // uppercase not canonical
        assert!(validate_manifest(&manifest).is_err());
        manifest.files[0].sha256 = "a".repeat(63);
        assert!(validate_manifest(&manifest).is_err());
        manifest.files[0].sha256 = "a".repeat(64);

        manifest.tokenizer_identity = String::new();
        assert!(validate_manifest(&manifest).is_err());
        manifest.tokenizer_identity = "tok-v1".to_string();
        manifest.files.clear();
        assert!(validate_manifest(&manifest).is_err());
    }

    #[test]
    fn failed_publish_cleanup_keeps_an_adopted_directory() {
        let root = std::env::temp_dir().join(format!(
            "okaki-registration-adopt-{}",
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir_all(root.join("unadopted")).unwrap();
        fs::create_dir_all(root.join("adopted")).unwrap();
        let registry = ModelRegistry::open_in_memory();
        registry
            .connection
            .execute(
                "INSERT INTO models (model_id, manifest_json, manifest_digest, \
                 registered_at_unix_ms) VALUES ('adopted', '{}', 'digest', 0)",
                [],
            )
            .expect("test row insert");

        // Without a READY row the failed publish removes the directory...
        registry.release_failed_publish(&root.join("unadopted"), "unadopted");
        assert!(!root.join("unadopted").exists());
        // ...with a READY row the directory is adopted and must survive.
        registry.release_failed_publish(&root.join("adopted"), "adopted");
        assert!(root.join("adopted").exists());

        drop(registry);
        let _ = fs::remove_dir_all(&root);
    }

    /// Registers a real model: writes staged files matching a fresh
    /// manifest's sizes and digests, then runs the full `register` flow.
    fn seed_registered(
        registry: &ModelRegistry,
        model_id: &str,
        models_root: &Path,
    ) -> (RegisteredModel, std::path::PathBuf) {
        let staged = std::env::temp_dir().join(format!(
            "okaki-registration-staged-{}-{}",
            model_id,
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir_all(&staged).unwrap();
        let mut manifest = test_manifest(model_id);
        for file in &mut manifest.files {
            let content = vec![b'x'; file.bytes as usize];
            fs::write(staged.join(&file.relative_path), &content).unwrap();
            file.sha256 = format!("{:x}", Sha256::digest(&content));
        }
        let registered = registry
            .register(&manifest, &staged, models_root)
            .expect("seeded registration succeeds");
        (registered, staged)
    }

    #[test]
    fn aliases_switch_and_resolve() {
        let root = std::env::temp_dir().join(format!(
            "okaki-registration-alias-{}",
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let registry = ModelRegistry::open_in_memory();

        assert!(matches!(
            registry.set_alias("small", "missing"),
            Err(RegistrationError::NotFound { .. })
        ));
        assert!(registry.set_alias("", "x").is_err());

        let (first, staged1) = seed_registered(&registry, "first", &root);
        let (second, staged2) = seed_registered(&registry, "second", &root);
        registry.set_alias("small", &first.model_id).unwrap();
        assert_eq!(
            registry.alias_of("small").unwrap().as_deref(),
            Some("first")
        );

        // Switching the alias replaces the previous target (RT-ADMGT-002).
        registry.set_alias("small", &second.model_id).unwrap();
        assert_eq!(
            registry.alias_of("small").unwrap().as_deref(),
            Some("second")
        );
        assert!(registry.aliases_for(&first.model_id).unwrap().is_empty());
        assert_eq!(
            registry.aliases_for(&second.model_id).unwrap(),
            vec!["small".to_string()]
        );
        assert_eq!(registry.alias_of("nope").unwrap(), None);

        drop(registry);
        let _ = fs::remove_dir_all(&root);
        let _ = fs::remove_dir_all(&staged1);
        let _ = fs::remove_dir_all(&staged2);
    }

    #[test]
    fn unregister_removes_row_alias_and_directory() {
        let root = std::env::temp_dir().join(format!(
            "okaki-registration-unregister-{}",
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let registry = ModelRegistry::open_in_memory();
        let (registered, staged) = seed_registered(&registry, "doomed", &root);
        let dir = root.join(&registered.model_id);
        assert!(dir.is_dir());
        registry
            .set_alias("gone-soon", &registered.model_id)
            .unwrap();

        let removed = registry.unregister(&registered.model_id, &root).unwrap();
        assert_eq!(removed.map(|r| r.model_id).as_deref(), Some("doomed"));
        assert!(registry.get(&registered.model_id).unwrap().is_none());
        assert!(registry.alias_of("gone-soon").unwrap().is_none());
        assert!(!dir.exists(), "the model directory must be removed");
        // Idempotent: unregistering an unknown model is not an error.
        assert!(registry
            .unregister(&registered.model_id, &root)
            .unwrap()
            .is_none());

        drop(registry);
        let _ = fs::remove_dir_all(&root);
        let _ = fs::remove_dir_all(&staged);
    }
}
