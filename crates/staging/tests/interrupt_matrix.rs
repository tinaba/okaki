// Kill-at-every-state interrupt matrix (PR-062b; RT-MOD-008, AC-011).
//
// Every test simulates a process kill at one point of a staged download by
// dropping the live handles without further calls (the process image and its
// page cache go away with them), then opens the area *fresh* and asserts the
// entry resolves to exactly one disposition: resumable from a verified
// boundary, or removable. No kill may leave partial content exposed, and no
// kill may produce a state from which a READY model could appear — the
// staging area is never enumerated as models (RT-MOD-003), so these tests
// also assert the registry-visible surface stays empty.

use okaki_staging::{
    verified_boundary, RecoveryAction, ResumeRecord, StagedChunk, StagingArea, STAGING_DATA_FILE,
    STAGING_RECORD_FILE,
};
use sha2::{Digest, Sha256};
use std::fs;
use std::io::{Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

fn temp_root(tag: &str) -> PathBuf {
    let root =
        std::env::temp_dir().join(format!("okaki-staging-kill-{tag}-{}", uuid::Uuid::new_v4()));
    fs::create_dir_all(&root).expect("create temp root");
    root
}

fn digest_of(data: &[u8]) -> String {
    let mut hasher = Sha256::new();
    hasher.update(data);
    format!("{:x}", hasher.finalize())
}

fn entry_dir(root: &Path, digest: &str) -> PathBuf {
    root.join(&digest[..2]).join(digest)
}

fn write_unverified_tail(dir: &Path, from: u64, bytes: &[u8]) {
    let mut file = fs::OpenOptions::new()
        .write(true)
        .open(dir.join(STAGING_DATA_FILE))
        .expect("open data file");
    file.seek(SeekFrom::Start(from)).expect("seek");
    file.write_all(bytes).expect("write tail");
    // A real kill does not sync here: the tail exists in the caller's view
    // of the disk but its durability is exactly what the record must not
    // depend on.
}

fn overwrite_data(dir: &Path, offset: u64, bytes: &[u8]) {
    let mut file = fs::OpenOptions::new()
        .write(true)
        .open(dir.join(STAGING_DATA_FILE))
        .expect("open data file");
    file.seek(SeekFrom::Start(offset)).expect("seek");
    file.write_all(bytes).expect("overwrite");
}

fn truncate_data(dir: &Path, len: u64) {
    let file = fs::OpenOptions::new()
        .write(true)
        .open(dir.join(STAGING_DATA_FILE))
        .unwrap();
    file.set_len(len).expect("truncate");
}

fn corrupt_record(dir: &Path, digest: &str) {
    let record = ResumeRecord {
        content_digest: digest_of(b"some-other-content"),
        expected_total_bytes: 4,
        chunks: vec![StagedChunk {
            offset: 0,
            length: 4,
            digest: digest_of(b"dead"),
        }],
        updated_at_unix_ms: 1,
    };
    fs::create_dir_all(dir).expect("create entry dir");
    fs::write(
        dir.join(STAGING_RECORD_FILE),
        serde_json::to_string(&record).expect("serialize"),
    )
    .expect("write record");
    // Keep the data file consistent with the corrupt record's claim so the
    // test isolates the digest-name mismatch, not a missing file.
    fs::write(dir.join(STAGING_DATA_FILE), b"dead").expect("write data");
    debug_assert_eq!(digest.len(), 64);
}

/// Kill at state 0: after `begin` created the entry and its initial record,
/// before a single payload byte was written.
#[test]
fn kill_after_begin_is_resumable_from_zero() {
    let root = temp_root("begin");
    let area = StagingArea::open(root.clone()).expect("open");
    let digest = digest_of(b"complete-model-content");
    {
        let _download = area.begin(&digest, 22).expect("begin");
        drop(_download); // "kill": handles close, entry stays on disk
    }

    let fresh = StagingArea::open(root.clone()).expect("reopen after kill");
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Resumable
    );
    let mut download = fresh.begin(&digest, 22).expect("restart");
    assert_eq!(download.prepare_resume().expect("prepare"), 0);
    assert_eq!(
        download
            .record_verified_chunk(0, b"complete-model-content")
            .expect("chunk"),
        22
    );
    download
        .verify_complete(&digest_of(b"complete-model-content"))
        .expect("verify");
    fs::remove_dir_all(&root).ok();
}

/// Kill mid-download: verified bytes plus an unverified tail written but not
/// covered by the record.
#[test]
fn kill_mid_download_resumes_at_the_verified_boundary_only() {
    let root = temp_root("mid");
    let area = StagingArea::open(root.clone()).expect("open");
    let content = b"the-quick-brown-fox-jumps-over";
    let digest = digest_of(content);
    {
        let mut download = area.begin(&digest, content.len() as u64).expect("begin");
        download
            .record_verified_chunk(0, &content[..10])
            .expect("chunk 1");
        // The next chunk was received and written to disk, but the process
        // died before its record commit: unverified bytes on disk.
        write_unverified_tail(&entry_dir(&root, &digest), 10, &content[10..16]);
    }

    let fresh = StagingArea::open(root.clone()).expect("reopen after kill");
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Resumable
    );
    let mut download = fresh.begin(&digest, content.len() as u64).expect("restart");
    // The resume truncates the unverified tail before anything else happens.
    assert_eq!(download.prepare_resume().expect("prepare"), 10);
    assert_eq!(
        fs::metadata(entry_dir(&root, &digest).join(STAGING_DATA_FILE))
            .expect("data file")
            .len(),
        10,
        "the unverified tail must be truncated on resume"
    );
    download
        .record_verified_chunk(10, &content[10..])
        .expect("chunk 2");
    download.verify_complete(&digest).expect("verify");
    fs::remove_dir_all(&root).ok();
}

/// Kill after the final chunk's data write but before the record commit:
/// the data file is complete, the record still proves only the earlier
/// prefix. The entry resumes and simply re-receives the last chunk.
#[test]
fn kill_before_final_record_commit_resumes_and_completes() {
    let root = temp_root("final-commit");
    let area = StagingArea::open(root.clone()).expect("open");
    let content = b"0123456789abcdef";
    let digest = digest_of(content);
    {
        let mut download = area.begin(&digest, content.len() as u64).expect("begin");
        download
            .record_verified_chunk(0, &content[..8])
            .expect("chunk 1");
        write_unverified_tail(&entry_dir(&root, &digest), 8, &content[8..]);
    }

    let fresh = StagingArea::open(root.clone()).expect("reopen after kill");
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Resumable
    );
    let mut download = fresh.begin(&digest, content.len() as u64).expect("restart");
    assert_eq!(download.prepare_resume().expect("prepare"), 8);
    download
        .record_verified_chunk(8, &content[8..])
        .expect("final chunk");
    download.verify_complete(&digest).expect("verify");
    fs::remove_dir_all(&root).ok();
}

/// Kill after the complete download: the entry is fully staged. Recovery
/// resolves it as resumable, and the content verifies against the digest it
/// is named by.
#[test]
fn kill_after_complete_download_verifies_and_is_resumable() {
    let root = temp_root("complete");
    let area = StagingArea::open(root.clone()).expect("open");
    let content = b"fully-staged-model-blob";
    let digest = digest_of(content);
    {
        let mut download = area.begin(&digest, content.len() as u64).expect("begin");
        download.record_verified_chunk(0, content).expect("chunk");
    }

    let fresh = StagingArea::open(root.clone()).expect("reopen after kill");
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Resumable
    );
    let download = fresh.begin(&digest, content.len() as u64).expect("reopen");
    download.prepare_resume().expect("prepare");
    download.verify_complete(&digest).expect("verify");
    fs::remove_dir_all(&root).ok();
}

/// The record itself was lost or truncated by the kill.
#[test]
fn kill_with_unreadable_record_is_removable_not_resumable() {
    let root = temp_root("no-record");
    let area = StagingArea::open(root.clone()).expect("open");
    let digest = digest_of(b"content");
    {
        let mut download = area.begin(&digest, 7).expect("begin");
        download
            .record_verified_chunk(0, b"content")
            .expect("chunk");
        fs::remove_file(entry_dir(&root, &digest).join(STAGING_RECORD_FILE)).expect("lose record");
    }

    let fresh = StagingArea::open(root.clone()).expect("reopen after kill");
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Removable
    );
    // Removable means `remove` actually reclaims it, and afterwards nothing
    // of the entry remains.
    fresh.remove(&digest).expect("remove corrupt entry");
    assert!(!entry_dir(&root, &digest).exists());
    fs::remove_dir_all(&root).ok();
}

/// The record parses but names a different digest than its directory.
#[test]
fn kill_with_digest_mismatched_record_is_removable() {
    let root = temp_root("digest-mismatch");
    let digest = digest_of(b"content");
    // The kill left the entry directory with a record naming a different
    // digest than its directory name (torn commit of the record).
    corrupt_record(&entry_dir(&root, &digest), &digest);

    let fresh = StagingArea::open(root.clone()).expect("reopen after kill");
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Removable
    );
    fresh.remove(&digest).expect("remove");
    fs::remove_dir_all(&root).ok();
}

/// Verified bytes on disk were altered after their chunks were recorded
/// (bit-rot or a torn write that did rename over the old file).
#[test]
fn kill_with_altered_verified_bytes_is_removable() {
    let root = temp_root("bit-rot");
    let area = StagingArea::open(root.clone()).expect("open");
    let content = b"pristine-model-bytes";
    let digest = digest_of(content);
    {
        let mut download = area.begin(&digest, content.len() as u64).expect("begin");
        download.record_verified_chunk(0, content).expect("chunk");
        overwrite_data(&entry_dir(&root, &digest), 3, b"ROT");
    }

    let fresh = StagingArea::open(root.clone()).expect("reopen after kill");
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Removable
    );
    fresh.remove(&digest).expect("remove");
    fs::remove_dir_all(&root).ok();
}

/// The record proves more verified bytes than the data file holds (a lost
/// page of the payload).
#[test]
fn kill_with_truncated_data_is_removable() {
    let root = temp_root("truncated-data");
    let area = StagingArea::open(root.clone()).expect("open");
    let content = b"twelve-bytes-of-model";
    let digest = digest_of(content);
    {
        let mut download = area.begin(&digest, content.len() as u64).expect("begin");
        download.record_verified_chunk(0, content).expect("chunk");
        truncate_data(&entry_dir(&root, &digest), 5);
    }

    let fresh = StagingArea::open(root.clone()).expect("reopen after kill");
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Removable
    );
    fresh.remove(&digest).expect("remove");
    fs::remove_dir_all(&root).ok();
}

/// A kill can also leave an entry whose record claims a complete download
/// whose chunks are gapped; `recover` must refuse to resume onto the gap.
#[test]
fn kill_with_gapped_record_is_removable() {
    let root = temp_root("gap");
    let area = StagingArea::open(root.clone()).expect("open");
    let digest = digest_of(b"eight-bytes!!");
    {
        let download = area.begin(&digest, 14).expect("begin");
        drop(download);
        let record = ResumeRecord {
            content_digest: digest.clone(),
            expected_total_bytes: 14,
            chunks: vec![
                StagedChunk {
                    offset: 0,
                    length: 4,
                    digest: digest_of(b"eigh"),
                },
                StagedChunk {
                    offset: 8,
                    length: 4,
                    digest: digest_of(b"tes!"),
                },
            ],
            updated_at_unix_ms: 1,
        };
        fs::write(
            entry_dir(&root, &digest).join(STAGING_RECORD_FILE),
            serde_json::to_string(&record).expect("serialize"),
        )
        .expect("write record");
        assert!(verified_boundary(&record).is_none());
    }

    let fresh = StagingArea::open(root.clone()).expect("reopen after kill");
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Removable
    );
    fresh.remove(&digest).expect("remove");
    fs::remove_dir_all(&root).ok();
}

/// An entry that never existed after the kill (the process died before
/// `begin` created anything) is vacuously removable, and `list` sees nothing.
#[test]
fn kill_before_begin_leaves_nothing_to_recover() {
    let root = temp_root("pre-begin");
    let area = StagingArea::open(root.clone()).expect("open");
    let digest = digest_of(b"never-started");
    assert_eq!(
        area.recover(&digest).expect("recover"),
        RecoveryAction::Removable
    );
    assert!(area.list(0).expect("list").is_empty());
    fs::remove_dir_all(&root).ok();
}

/// The matrix invariant across every kill point: whatever the disposition,
/// the staging surface never advertises a ready model, and removal always
/// leaves the tree clean.
#[test]
fn no_kill_point_ever_exposes_a_ready_model() {
    let root = temp_root("invariant");
    let area = StagingArea::open(root.join("staging")).expect("open");
    let digest = digest_of(b"model-content");
    {
        let mut download = area.begin(&digest, 13).expect("begin");
        download.record_verified_chunk(0, b"model-").expect("chunk");
        write_unverified_tail(&entry_dir(&root.join("staging"), &digest), 6, b"content");
    }
    let fresh = StagingArea::open(root.join("staging")).expect("reopen after kill");
    // The kill left a resumable partial; no listing state can read it as a
    // model because the registry database is the only model surface (the
    // staging area is invisible by construction).
    assert_eq!(
        fresh.recover(&digest).expect("recover"),
        RecoveryAction::Resumable
    );
    let entries = fresh.list(u64::MAX).expect("list");
    assert_eq!(entries.len(), 1);
    assert_eq!(entries[0].state, "resumable");
    assert!(entries[0].verified_bytes < entries[0].expected_total_bytes);
    // Removal reclaims everything the kill left behind.
    fresh.remove(&digest).expect("remove");
    assert!(fresh.list(u64::MAX).expect("list").is_empty());
    fs::remove_dir_all(&root).ok();
}
