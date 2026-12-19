// Observable-behaviour tests for the staging area contract (PR-059;
// RT-MOD-003/004/009). Every test drives the public API against a real
// directory tree; nothing here checks internal representation.

use okaki_staging::{
    is_content_digest, verified_boundary, ResumeRecord, StagedChunk, StagingArea, StagingError,
    STAGING_DATA_FILE, STAGING_RECORD_FILE, STAGING_RETENTION_MAX_AGE_SECS,
};
use sha2::{Digest, Sha256};

fn temp_root(tag: &str) -> std::path::PathBuf {
    let root =
        std::env::temp_dir().join(format!("okaki-staging-test-{tag}-{}", uuid::Uuid::new_v4()));
    std::fs::create_dir_all(&root).expect("create temp root");
    root
}

fn digest_of(data: &[u8]) -> String {
    let mut hasher = Sha256::new();
    hasher.update(data);
    format!("{:x}", hasher.finalize())
}

fn area(tag: &str) -> (StagingArea, std::path::PathBuf) {
    let root = temp_root(tag);
    (StagingArea::open(root.clone()).expect("open area"), root)
}

fn cleanup(root: &std::path::Path) {
    let _ = std::fs::remove_dir_all(root);
}

#[test]
fn content_digest_shape_is_strict_lower_hex() {
    assert!(is_content_digest(&"a".repeat(64)));
    assert!(is_content_digest(&"0123456789abcdef".repeat(4)));
    // Uppercase, short, long, and non-hex identifiers never name a path.
    assert!(!is_content_digest(&"A".repeat(64)));
    assert!(!is_content_digest(&"a".repeat(63)));
    assert!(!is_content_digest(&"a".repeat(65)));
    assert!(!is_content_digest(&"g".repeat(64)));
    assert!(!is_content_digest(""));
}

#[test]
fn begin_creates_content_addressed_invisible_layout() {
    let (area, root) = area("layout");
    let digest = digest_of(b"model-bytes");
    let download = area.begin(&digest, 1024).expect("begin");
    let dir = root.join(&digest[..2]).join(&digest);
    assert!(dir.is_dir());
    assert!(dir.join(STAGING_RECORD_FILE).is_file());
    // Content addressing: the directory is named by the digest, never by a
    // model name, and sits under the (invisible) staging root — the registry
    // database is the only thing model listing reads (RT-MOD-003).
    assert_eq!(download.content_digest(), &digest);
    assert_eq!(download.expected_total_bytes(), 1024);
    assert_eq!(download.resume_offset().expect("offset"), 0);
    cleanup(&root);
}

#[test]
fn begin_rejects_non_digest_identifiers() {
    let (area, root) = area("bad-id");
    let err = area.begin("../escape", 10).expect_err("must reject");
    assert!(matches!(err, StagingError::IdInvalid(_)));
    assert_eq!(err.code().0, "OKK-MDL-STAGING-ID-INVALID");
    // No traversal directory was created beside the root.
    assert!(!root.parent().unwrap().join("escape").exists());
    cleanup(&root);
}

#[test]
fn chunks_record_a_contiguous_verified_boundary() {
    let (area, root) = area("boundary");
    let digest = digest_of(b"content");
    let mut download = area.begin(&digest, 12).expect("begin");
    let (part_a, part_b) = (&b"hello "[..], &b"world!"[..]);
    let next = download.record_verified_chunk(0, part_a).expect("chunk 0");
    assert_eq!(next, 6);
    let next = download.record_verified_chunk(6, part_b).expect("chunk 6");
    assert_eq!(next, 12);
    assert_eq!(download.resume_offset().expect("offset"), 12);
    let dir = root.join(&digest[..2]).join(&digest);
    assert_eq!(
        std::fs::metadata(dir.join(STAGING_DATA_FILE))
            .unwrap()
            .len(),
        12
    );
    cleanup(&root);
}

#[test]
fn chunk_at_the_wrong_offset_is_refused_fail_closed() {
    let (area, root) = area("wrong-offset");
    let digest = digest_of(b"content");
    let mut download = area.begin(&digest, 12).expect("begin");
    // A caller that skipped bytes cannot record them: the download must be
    // restarted rather than expose a gap (RT-MOD-004).
    let err = download
        .record_verified_chunk(4, b"gap-bytes")
        .expect_err("must refuse");
    assert!(matches!(err, StagingError::Corrupt { .. }));
    assert_eq!(err.code().0, "OKK-MDL-STAGING-CORRUPT");
    cleanup(&root);
}

#[test]
fn resume_truncates_unverified_tail_and_reopens() {
    let (area, root) = area("resume");
    let digest = digest_of(b"content");
    let mut download = area.begin(&digest, 12).expect("begin");
    download.record_verified_chunk(0, b"hello ").expect("chunk");
    let dir = root.join(&digest[..2]).join(&digest);
    // Simulate a crash after writing but before committing the record:
    // the data file holds unverified bytes beyond the verified boundary.
    {
        use std::io::{Seek, SeekFrom, Write};
        let mut file = std::fs::OpenOptions::new()
            .write(true)
            .open(dir.join(STAGING_DATA_FILE))
            .unwrap();
        file.seek(SeekFrom::Start(6)).unwrap();
        file.write_all(b"XXXXunverified").unwrap();
    }
    assert_eq!(
        std::fs::metadata(dir.join(STAGING_DATA_FILE))
            .unwrap()
            .len(),
        20
    );

    // A reopened download resumes only at the verified boundary.
    let mut reopened = area.begin(&digest, 12).expect("reopen");
    let boundary = reopened.prepare_resume().expect("prepare");
    assert_eq!(boundary, 6);
    assert_eq!(
        std::fs::metadata(dir.join(STAGING_DATA_FILE))
            .unwrap()
            .len(),
        6,
        "unverified tail must be truncated before resume"
    );
    let next = reopened
        .record_verified_chunk(boundary, b"world!")
        .expect("chunk after resume");
    assert_eq!(next, 12);
    cleanup(&root);
}

#[test]
fn non_contiguous_record_is_reported_corrupt_not_repaired() {
    let (area, root) = area("non-contiguous");
    let digest = digest_of(b"content");
    let dir = root.join(&digest[..2]).join(&digest);
    std::fs::create_dir_all(&dir).unwrap();
    let record = ResumeRecord {
        content_digest: digest.clone(),
        expected_total_bytes: 12,
        chunks: vec![
            StagedChunk {
                offset: 0,
                length: 6,
                digest: digest_of(b"hello ").clone(),
            },
            // Gap: next chunk starts at 7, not 6.
            StagedChunk {
                offset: 7,
                length: 6,
                digest: digest_of(b"world!").clone(),
            },
        ],
        updated_at_unix_ms: 1_700_000_000_000,
    };
    std::fs::write(
        dir.join(STAGING_RECORD_FILE),
        serde_json::to_string(&record).unwrap(),
    )
    .unwrap();
    assert!(verified_boundary(&record).is_none());

    let reopened = area.begin(&digest, 12).expect("begin loads record");
    let err = reopened.prepare_resume().expect_err("must refuse");
    assert_eq!(err.code().0, "OKK-MDL-STAGING-CORRUPT");
    // ... but the entry stays discoverable and removable (RT-MOD-009).
    let entries = area.list(1_700_000_000_000).expect("list");
    assert_eq!(entries.len(), 1);
    assert_eq!(entries[0].state, "corrupt");
    assert_eq!(area.remove(&digest).expect("remove"), 0);
    cleanup(&root);
}

#[test]
fn record_naming_another_digest_is_refused() {
    let (area, root) = area("digest-mismatch");
    let digest_a = digest_of(b"aaa");
    let digest_b = digest_of(b"bbb");
    let dir = root.join(&digest_a[..2]).join(&digest_a);
    std::fs::create_dir_all(&dir).unwrap();
    let record = ResumeRecord {
        content_digest: digest_b.clone(),
        expected_total_bytes: 1,
        chunks: Vec::new(),
        updated_at_unix_ms: 1_700_000_000_000,
    };
    std::fs::write(
        dir.join(STAGING_RECORD_FILE),
        serde_json::to_string(&record).unwrap(),
    )
    .unwrap();
    let err = area.begin(&digest_a, 1).expect_err("must refuse");
    assert!(matches!(err, StagingError::Corrupt { .. }));
    cleanup(&root);
}

#[test]
fn list_reports_age_staleness_and_discovery() {
    let (area, root) = area("list");
    let fresh = digest_of(b"fresh");
    let old = digest_of(b"old");
    area.begin(&fresh, 1).expect("begin fresh");
    area.begin(&old, 1).expect("begin old");
    // Rewind the older entry's record past the retention window.
    let dir = root.join(&old[..2]).join(&old);
    let path = dir.join(STAGING_RECORD_FILE);
    let mut record: ResumeRecord =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).unwrap();
    record.updated_at_unix_ms = 1_600_000_000_000;
    std::fs::write(&path, serde_json::to_string(&record).unwrap()).unwrap();

    let now = 1_700_000_000_000;
    let entries = area.list(now).expect("list");
    assert_eq!(entries.len(), 2, "stale content stays discoverable");
    let fresh_entry = entries.iter().find(|e| e.id == fresh).expect("fresh");
    let old_entry = entries.iter().find(|e| e.id == old).expect("old");
    assert_eq!(fresh_entry.state, "resumable");
    assert!(!fresh_entry.stale);
    assert_eq!(old_entry.state, "resumable");
    assert!(old_entry.stale, "past the retention window");
    assert!(old_entry.age_seconds > STAGING_RETENTION_MAX_AGE_SECS);
    cleanup(&root);
}

#[test]
fn remove_reclaims_bytes_and_is_fail_closed_on_absent_or_invalid() {
    let (area, root) = area("remove");
    let digest = digest_of(b"remove-me");
    let mut download = area.begin(&digest, 6).expect("begin");
    download.record_verified_chunk(0, b"hello ").expect("chunk");

    let err = area.remove(&digest_of(b"other")).expect_err("absent");
    assert!(matches!(err, StagingError::Absent(_)));
    assert_eq!(err.code().0, "OKK-MDL-STAGING-ABSENT");
    let err = area.remove("not-a-digest").expect_err("invalid");
    assert!(matches!(err, StagingError::IdInvalid(_)));

    let reclaimed = area.remove(&digest).expect("remove");
    assert_eq!(reclaimed, 6);
    assert!(!root.join(&digest[..2]).join(&digest).exists());
    assert!(area.list(0).expect("list").is_empty());
    cleanup(&root);
}

#[test]
fn verify_complete_rehashes_staged_content() {
    let (area, root) = area("verify");
    let content = b"the quick brown fox jumps";
    let digest = digest_of(content);
    let mut download = area.begin(&digest, content.len() as u64).expect("begin");
    download
        .record_verified_chunk(0, &content[..10])
        .expect("chunk 1");
    download
        .record_verified_chunk(10, &content[10..])
        .expect("chunk 2");

    download.verify_complete(&digest).expect("verify");
    // A digest mismatch refuses: the entry is corrupt until removed.
    let err = download
        .verify_complete(&digest_of(b"other"))
        .expect_err("must refuse");
    assert_eq!(err.code().0, "OKK-MDL-STAGING-CORRUPT");
    cleanup(&root);
}

#[test]
fn relative_root_is_refused_fail_closed() {
    let err =
        StagingArea::open(std::path::PathBuf::from("relative/staging")).expect_err("must refuse");
    assert!(matches!(err, StagingError::Io { .. }));
}

#[test]
fn truncated_data_file_below_verified_boundary_is_refused() {
    let (area, root) = area("truncated");
    let digest = digest_of(b"content");
    let mut download = area.begin(&digest, 12).expect("begin");
    download.record_verified_chunk(0, b"hello ").expect("chunk");
    let dir = root.join(&digest[..2]).join(&digest);
    // A crash or bit-rot removed verified bytes below the boundary; the
    // recorded progress can no longer be trusted.
    std::fs::OpenOptions::new()
        .write(true)
        .open(dir.join(STAGING_DATA_FILE))
        .unwrap()
        .set_len(2)
        .unwrap();

    let reopened = area.begin(&digest, 12).expect("reopen");
    let err = reopened.prepare_resume().expect_err("must refuse");
    assert_eq!(err.code().0, "OKK-MDL-STAGING-CORRUPT");
    cleanup(&root);
}

#[test]
fn altered_verified_bytes_below_boundary_are_refused() {
    let (area, root) = area("altered");
    let digest = digest_of(b"content");
    let mut download = area.begin(&digest, 12).expect("begin");
    download.record_verified_chunk(0, b"hello ").expect("chunk");
    let dir = root.join(&digest[..2]).join(&digest);
    // Bit-rot rewrote a byte below the verified boundary; the per-chunk
    // digests must catch it instead of resuming onto corrupt data.
    {
        use std::io::{Seek, SeekFrom, Write};
        let mut file = std::fs::OpenOptions::new()
            .write(true)
            .open(dir.join(STAGING_DATA_FILE))
            .unwrap();
        file.seek(SeekFrom::Start(0)).unwrap();
        file.write_all(b"J").unwrap();
    }

    let reopened = area.begin(&digest, 12).expect("reopen");
    let err = reopened.prepare_resume().expect_err("must refuse");
    assert_eq!(err.code().0, "OKK-MDL-STAGING-CORRUPT");
    cleanup(&root);
}

#[test]
fn missing_data_file_with_proven_prefix_is_corrupt_not_resumable() {
    let (area, root) = area("missing-data");
    let digest = digest_of(b"content");
    let mut download = area.begin(&digest, 12).expect("begin");
    download.record_verified_chunk(0, b"hello ").expect("chunk");
    let dir = root.join(&digest[..2]).join(&digest);
    std::fs::remove_file(dir.join(STAGING_DATA_FILE)).unwrap();

    let listing = area.list(0).expect("list");
    assert_eq!(listing[0].state, "corrupt");

    let reopened = area.begin(&digest, 12).expect("reopen");
    let err = reopened.prepare_resume().expect_err("must refuse");
    assert_eq!(err.code().0, "OKK-MDL-STAGING-CORRUPT");
    cleanup(&root);
}

#[cfg(unix)]
#[test]
fn symlinked_shard_is_refused_for_removal_and_survives() {
    use std::os::unix::fs::symlink;

    let (area, root) = area("symlink-shard");
    let digest = digest_of(b"content");
    let outside = temp_root("symlink-outside");
    let foreign = outside.join("precious");
    std::fs::create_dir_all(foreign.join(&digest)).unwrap();
    std::fs::write(foreign.join(&digest).join(STAGING_DATA_FILE), b"keep").unwrap();
    symlink(&foreign, root.join(&digest[..2])).expect("symlink shard");

    let err = area.remove(&digest).expect_err("must refuse");
    assert_eq!(err.code().0, "OKK-MDL-STAGING-CORRUPT");
    assert!(
        foreign.join(&digest).join(STAGING_DATA_FILE).exists(),
        "removal must not follow a linked shard outside the staging root"
    );
    cleanup(&root);
    cleanup(&outside);
}
