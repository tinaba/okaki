//! Admission plan history persistence (PR-032).
//!
//! Design §6.1/§6.2 require dry-run plans — including rejected (`NOT_RUNNABLE`)
//! plans — to be retained so their structured advisories (`{suggestion_kind,
//! field, target_value, expected_effect, kb_id}`) stay auditable (PM-03).
//! Advisories are persisted **per field** in explicit columns, not only inside
//! the opaque plan JSON, so they can be read back and rendered through the
//! shared canonical renderer (`okaki_admission_planner::canonical_advisories_json`)
//! identically to the CLI.
//!
//! Persistence is fail-closed: a plan that cannot be recorded is never
//! returned (`OKK-ADM-0003`), so a plan without an audit trail cannot leak
//! out of the control plane.

use crate::ApiError;
use errors::{codes, ErrorCode, OkakiError};
use okaki_admission_planner::AdvisoryWarning;
use rusqlite::{params, Connection};
use serde::Serialize;
use std::path::Path;

/// A plan-history row summary (list endpoint).
#[derive(Serialize)]
pub struct PlanSummary {
    pub plan_id: String,
    pub created_at: String,
    pub model_id: String,
    pub model_revision: String,
    pub execution_class: String,
    pub backend: String,
    pub limiting_resource: Option<String>,
    pub plan_digest: String,
    pub advisory_count: i64,
}

/// A full plan-history record (detail endpoint): summary fields plus the
/// advisories reconstructed from their structured columns and the persisted
/// Appendix A.3 plan JSON.
#[derive(Serialize)]
pub struct PlanRecord {
    pub plan_id: String,
    pub created_at: String,
    pub model_id: String,
    pub model_revision: String,
    pub execution_class: String,
    pub backend: String,
    pub limiting_resource: Option<String>,
    pub plan_digest: String,
    pub advisories: Vec<AdvisoryWarning>,
    pub plan_json: String,
}

/// The single applied admission (PR-033, RT-ADM-004..007): the durable
/// proof that admission succeeded and that a model load is permitted (the
/// RT-ADM-006 gate). The control plane runs one active model instance, so
/// at most one admission is applied at a time; applying another plan (or
/// failing revalidation of the applied plan) invalidates the previous one.
#[derive(Clone, Debug, PartialEq, Eq, Serialize)]
pub struct AppliedAdmission {
    pub plan_id: String,
    pub applied_at: String,
    pub model_id: String,
    pub model_revision: String,
    pub plan_digest: String,
    pub execution_class: String,
    pub backend: String,
    /// GPU offload layer count at apply time (RT-ADM-007 invalidation key).
    pub gpu_layers: i64,
    /// Invalidation keys of RT-ADM-007: slots, context limit, KV format.
    pub slots: i64,
    pub context_limit_tokens: i64,
    pub kv_format: String,
}

/// Maximum number of plans retained in the history (design §6.2: the plan
/// history is an audit aid, not an archive). Recording prunes the oldest
/// plans beyond this cap in the same transaction, so an unbounded local
/// caller cannot fill the state volume through repeated dry-runs.
pub(crate) const MAX_PLANS_RETAINED: i64 = 1024;

pub struct PlanHistoryStore {
    connection: Connection,
}

fn storage_error(context: &str, err: rusqlite::Error) -> OkakiError {
    OkakiError::new(
        ErrorCode(codes::OKK_ADM_0003),
        format!("admission plan history {context}: {err}"),
    )
}

/// Maps a storage failure to the fail-closed HTTP response (`OKK-ADM-0003`).
pub(crate) fn http_error(err: &OkakiError) -> (axum::http::StatusCode, axum::Json<ApiError>) {
    (
        axum::http::StatusCode::INTERNAL_SERVER_ERROR,
        axum::Json(ApiError {
            code: err.code.0,
            message: err.message.clone(),
        }),
    )
}

impl PlanHistoryStore {
    pub fn open(path: &Path) -> Result<Self, OkakiError> {
        let connection = Connection::open(path).map_err(|e| {
            storage_error(&format!("failed to open database at {}", path.display()), e)
        })?;
        Self::initialize(connection)
    }

    /// In-memory store for unit tests (same schema, no filesystem).
    #[cfg(test)]
    pub(crate) fn open_in_memory() -> Self {
        Self::initialize(Connection::open_in_memory().expect("in-memory database"))
            .expect("in-memory plan-history schema")
    }

    /// Underlying connection, for tests that corrupt the schema to exercise
    /// the fail-closed persistence path.
    #[cfg(test)]
    pub(crate) fn connection(&self) -> &Connection {
        &self.connection
    }

    fn initialize(connection: Connection) -> Result<Self, OkakiError> {
        connection
            .execute_batch(
                r#"
            CREATE TABLE IF NOT EXISTS plans (
                plan_id TEXT PRIMARY KEY,
                created_at TEXT NOT NULL,
                model_id TEXT NOT NULL,
                model_revision TEXT NOT NULL,
                execution_class TEXT NOT NULL,
                backend TEXT NOT NULL,
                limiting_resource TEXT,
                plan_digest TEXT NOT NULL,
                plan_json TEXT NOT NULL
            );
            CREATE TABLE IF NOT EXISTS advisories (
                plan_id TEXT NOT NULL REFERENCES plans(plan_id),
                idx INTEGER NOT NULL,
                suggestion_kind TEXT NOT NULL,
                field TEXT NOT NULL,
                target_value TEXT NOT NULL,
                expected_effect TEXT NOT NULL,
                kb_id TEXT NOT NULL,
                PRIMARY KEY (plan_id, idx)
            );
            CREATE TABLE IF NOT EXISTS applied_admissions (
                id INTEGER PRIMARY KEY CHECK (id = 1),
                plan_id TEXT NOT NULL,
                applied_at TEXT NOT NULL,
                model_id TEXT NOT NULL,
                model_revision TEXT NOT NULL,
                plan_digest TEXT NOT NULL,
                execution_class TEXT NOT NULL,
                backend TEXT NOT NULL,
                gpu_layers INTEGER NOT NULL,
                slots INTEGER NOT NULL,
                context_limit_tokens INTEGER NOT NULL,
                kv_format TEXT NOT NULL
            );
            "#,
            )
            .map_err(|e| storage_error("failed to create plan-history schema", e))?;
        Ok(Self { connection })
    }

    /// Records one dry-run plan (accepted or `NOT_RUNNABLE`) with all of its
    /// structured advisory fields, atomically. Fails closed as `OKK-ADM-0003`
    /// without leaving a partial row behind.
    pub fn record_plan(
        &self,
        plan: &okaki_admission_planner::AdmissionPlan,
        model_id: &str,
        plan_json: &str,
    ) -> Result<(), OkakiError> {
        let tx = self
            .connection
            .unchecked_transaction()
            .map_err(|e| storage_error("failed to begin transaction", e))?;
        tx.execute(
            "INSERT INTO plans (plan_id, created_at, model_id, model_revision, execution_class, \
             backend, limiting_resource, plan_digest, plan_json) \
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)",
            params![
                plan.plan_id,
                plan.created_at,
                model_id,
                plan.model_revision,
                plan.execution_class,
                plan.backend,
                plan.limiting_resource,
                plan.plan_digest,
                plan_json,
            ],
        )
        .map_err(|e| storage_error("failed to insert plan", e))?;
        for (idx, advisory) in plan.warnings.iter().enumerate() {
            tx.execute(
                "INSERT INTO advisories (plan_id, idx, suggestion_kind, field, target_value, \
                 expected_effect, kb_id) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)",
                params![
                    plan.plan_id,
                    idx as i64,
                    advisory.suggestion_kind,
                    advisory.field,
                    advisory.target_value,
                    advisory.expected_effect,
                    advisory.kb_id,
                ],
            )
            .map_err(|e| storage_error("failed to insert advisories", e))?;
        }
        Self::prune_oldest(&tx)?;
        tx.commit()
            .map_err(|e| storage_error("failed to commit plan record", e))?;
        Ok(())
    }

    /// Bounded retention: drop the oldest plans beyond [`MAX_PLANS_RETAINED`]
    /// together with their advisories, so the history cannot grow without
    /// limit. Runs inside the recording transaction.
    ///
    /// The plan referenced by the applied admission is exempt: pruning it
    /// would leave the live RT-ADM-006 load gate pointing at a 404 plan
    /// record (PR review). Eviction therefore walks the oldest *non-active*
    /// plans first; the active gate plan is only evicted after it is
    /// superseded or invalidated.
    fn prune_oldest(tx: &rusqlite::Transaction) -> Result<(), OkakiError> {
        let total: i64 = tx
            .query_row(
                "SELECT COUNT(*) FROM plans \
                 WHERE plan_id NOT IN (SELECT plan_id FROM applied_admissions)",
                [],
                |row| row.get(0),
            )
            .map_err(|e| storage_error("failed to count plans", e))?;
        // Note: `saturating_sub` clamps at `i64::MIN`, not at zero, and a
        // negative SQLite `LIMIT` means *unlimited* — compare explicitly.
        let excess = if total > MAX_PLANS_RETAINED {
            total - MAX_PLANS_RETAINED
        } else {
            0
        };
        if excess == 0 {
            return Ok(());
        }
        tx.execute(
            "DELETE FROM advisories WHERE plan_id IN ( \
                 SELECT plan_id FROM plans \
                 WHERE plan_id NOT IN (SELECT plan_id FROM applied_admissions) \
                 ORDER BY rowid LIMIT ?1)",
            params![excess],
        )
        .map_err(|e| storage_error("failed to prune advisories", e))?;
        tx.execute(
            "DELETE FROM plans WHERE plan_id IN ( \
                 SELECT plan_id FROM plans \
                 WHERE plan_id NOT IN (SELECT plan_id FROM applied_admissions) \
                 ORDER BY rowid LIMIT ?1)",
            params![excess],
        )
        .map_err(|e| storage_error("failed to prune plans", e))?;
        Ok(())
    }

    /// Records the applied admission (PR-033), atomically replacing the
    /// single active gate row. Returns the previously applied admission when
    /// one existed: that admission is thereby invalidated (RT-ADM-007 — one
    /// active model instance, so a new apply supersedes the old admission).
    /// Fail-closed as `OKK-ADM-0003`: an admission that cannot be persisted
    /// is never reported as applied.
    pub fn record_applied(
        &self,
        admission: &AppliedAdmission,
    ) -> Result<Option<AppliedAdmission>, OkakiError> {
        let previous = self.get_applied()?;
        let tx = self
            .connection
            .unchecked_transaction()
            .map_err(|e| storage_error("failed to begin apply transaction", e))?;
        tx.execute(
            "INSERT OR REPLACE INTO applied_admissions (id, plan_id, applied_at, model_id, \
             model_revision, plan_digest, execution_class, backend, gpu_layers, slots, \
             context_limit_tokens, kv_format) \
             VALUES (1, ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)",
            params![
                admission.plan_id,
                admission.applied_at,
                admission.model_id,
                admission.model_revision,
                admission.plan_digest,
                admission.execution_class,
                admission.backend,
                admission.gpu_layers,
                admission.slots,
                admission.context_limit_tokens,
                admission.kv_format,
            ],
        )
        .map_err(|e| storage_error("failed to record applied admission", e))?;
        tx.commit()
            .map_err(|e| storage_error("failed to commit applied admission", e))?;
        Ok(previous)
    }

    /// The currently applied admission, if any (RT-ADM-006 gate read).
    pub fn get_applied(&self) -> Result<Option<AppliedAdmission>, OkakiError> {
        match self.connection.query_row(
            "SELECT plan_id, applied_at, model_id, model_revision, plan_digest, \
                 execution_class, backend, gpu_layers, slots, context_limit_tokens, \
                 kv_format FROM applied_admissions WHERE id = 1",
            [],
            |row| {
                Ok(AppliedAdmission {
                    plan_id: row.get(0)?,
                    applied_at: row.get(1)?,
                    model_id: row.get(2)?,
                    model_revision: row.get(3)?,
                    plan_digest: row.get(4)?,
                    execution_class: row.get(5)?,
                    backend: row.get(6)?,
                    gpu_layers: row.get(7)?,
                    slots: row.get(8)?,
                    context_limit_tokens: row.get(9)?,
                    kv_format: row.get(10)?,
                })
            },
        ) {
            Ok(admission) => Ok(Some(admission)),
            Err(rusqlite::Error::QueryReturnedNoRows) => Ok(None),
            Err(e) => Err(storage_error("failed to read applied admission", e)),
        }
    }

    /// Invalidates the applied admission when it references `plan_id`
    /// (RT-ADM-007: revalidation failure of the applied plan clears the
    /// load gate). Returns the removed admission, or `None` when a different
    /// admission is applied or none is.
    pub fn invalidate_applied(
        &self,
        plan_id: &str,
    ) -> Result<Option<AppliedAdmission>, OkakiError> {
        let current = self.get_applied()?;
        if !current.as_ref().is_some_and(|a| a.plan_id == plan_id) {
            return Ok(None);
        }
        self.connection
            .execute("DELETE FROM applied_admissions WHERE id = 1", [])
            .map_err(|e| storage_error("failed to invalidate applied admission", e))?;
        Ok(current)
    }

    /// Recorded plans, newest first (insertion order).
    pub fn list_plans(&self) -> Result<Vec<PlanSummary>, OkakiError> {
        let mut statement = self
            .connection
            .prepare(
                "SELECT p.plan_id, p.created_at, p.model_id, p.model_revision, \
                 p.execution_class, p.backend, p.limiting_resource, p.plan_digest, \
                 (SELECT COUNT(*) FROM advisories a WHERE a.plan_id = p.plan_id) \
                 FROM plans p ORDER BY p.rowid DESC",
            )
            .map_err(|e| storage_error("failed to prepare plan list", e))?;
        let rows = statement
            .query_map([], |row| {
                Ok(PlanSummary {
                    plan_id: row.get(0)?,
                    created_at: row.get(1)?,
                    model_id: row.get(2)?,
                    model_revision: row.get(3)?,
                    execution_class: row.get(4)?,
                    backend: row.get(5)?,
                    limiting_resource: row.get(6)?,
                    plan_digest: row.get(7)?,
                    advisory_count: row.get(8)?,
                })
            })
            .map_err(|e| storage_error("failed to read plan list", e))?;
        rows.collect::<Result<Vec<_>, _>>()
            .map_err(|e| storage_error("failed to read plan list", e))
    }

    /// The full record for one plan id, with advisories reconstructed from
    /// their structured columns (rendering then matches the canonical form
    /// byte-for-byte).
    pub fn get_plan(&self, plan_id: &str) -> Result<Option<PlanRecord>, OkakiError> {
        let mut statement = self
            .connection
            .prepare(
                "SELECT plan_id, created_at, model_id, model_revision, execution_class, \
                 backend, limiting_resource, plan_digest, plan_json FROM plans \
                 WHERE plan_id = ?1",
            )
            .map_err(|e| storage_error("failed to prepare plan lookup", e))?;
        let mut rows = statement
            .query(params![plan_id])
            .map_err(|e| storage_error("failed to look up plan", e))?;
        let Some(found) = rows
            .next()
            .map_err(|e| storage_error("failed to look up plan", e))?
        else {
            return Ok(None);
        };
        let record = PlanRecord {
            plan_id: found
                .get(0)
                .map_err(|e| storage_error("failed to read plan", e))?,
            created_at: found
                .get(1)
                .map_err(|e| storage_error("failed to read plan", e))?,
            model_id: found
                .get(2)
                .map_err(|e| storage_error("failed to read plan", e))?,
            model_revision: found
                .get(3)
                .map_err(|e| storage_error("failed to read plan", e))?,
            execution_class: found
                .get(4)
                .map_err(|e| storage_error("failed to read plan", e))?,
            backend: found
                .get(5)
                .map_err(|e| storage_error("failed to read plan", e))?,
            limiting_resource: found
                .get(6)
                .map_err(|e| storage_error("failed to read plan", e))?,
            plan_digest: found
                .get(7)
                .map_err(|e| storage_error("failed to read plan", e))?,
            plan_json: found
                .get(8)
                .map_err(|e| storage_error("failed to read plan", e))?,
            advisories: Vec::new(),
        };
        let mut advisory_statement = self
            .connection
            .prepare(
                "SELECT suggestion_kind, field, target_value, expected_effect, kb_id \
                 FROM advisories WHERE plan_id = ?1 ORDER BY idx",
            )
            .map_err(|e| storage_error("failed to prepare advisory lookup", e))?;
        let advisory_rows = advisory_statement
            .query_map(params![record.plan_id], |row| {
                Ok(AdvisoryWarning {
                    suggestion_kind: row.get(0)?,
                    field: row.get(1)?,
                    target_value: row.get(2)?,
                    expected_effect: row.get(3)?,
                    kb_id: row.get(4)?,
                })
            })
            .map_err(|e| storage_error("failed to read advisories", e))?;
        let advisories = advisory_rows
            .collect::<Result<Vec<_>, _>>()
            .map_err(|e| storage_error("failed to read advisories", e))?;
        Ok(Some(PlanRecord {
            advisories,
            ..record
        }))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The history is bounded: recording prunes the oldest plans beyond
    /// [`MAX_PLANS_RETAINED`], so repeated dry-runs cannot fill the state
    /// volume (review finding: unbounded disk use).
    #[test]
    fn pruning_keeps_only_the_newest_retention_cap_plans() {
        let store = PlanHistoryStore::open_in_memory();
        let tx = store.connection.unchecked_transaction().unwrap();
        for i in 0..(MAX_PLANS_RETAINED + 5) {
            tx.execute(
                "INSERT INTO plans (plan_id, created_at, model_id, model_revision, \
                 execution_class, backend, limiting_resource, plan_digest, plan_json) \
                 VALUES (?1, 't', 'm', 'r', 'c', 'b', NULL, 'd', '{}')",
                params![format!("plan-{i:05}")],
            )
            .unwrap();
        }
        PlanHistoryStore::prune_oldest(&tx).unwrap();
        let count: i64 = tx
            .query_row("SELECT COUNT(*) FROM plans", [], |row| row.get(0))
            .unwrap();
        assert_eq!(count, MAX_PLANS_RETAINED);
        let newest: String = tx
            .query_row(
                "SELECT plan_id FROM plans ORDER BY rowid DESC LIMIT 1",
                [],
                |row| row.get(0),
            )
            .unwrap();
        assert_eq!(newest, format!("plan-{:05}", MAX_PLANS_RETAINED + 4));
        let oldest: String = tx
            .query_row(
                "SELECT plan_id FROM plans ORDER BY rowid LIMIT 1",
                [],
                |row| row.get(0),
            )
            .unwrap();
        assert_eq!(oldest, "plan-00005");
        tx.commit().unwrap();
    }

    /// The plan referenced by the applied admission survives pruning even
    /// when it is the oldest plan (PR review: pruning the active gate plan
    /// would make apply's own revalidation 404 while the gate stays live).
    #[test]
    fn pruning_exempts_the_applied_admission_plan() {
        let store = PlanHistoryStore::open_in_memory();
        let tx = store.connection.unchecked_transaction().unwrap();
        for i in 0..(MAX_PLANS_RETAINED + 5) {
            tx.execute(
                "INSERT INTO plans (plan_id, created_at, model_id, model_revision, \
                 execution_class, backend, limiting_resource, plan_digest, plan_json) \
                 VALUES (?1, 't', 'm', 'r', 'c', 'b', NULL, 'd', '{}')",
                params![format!("plan-{i:05}")],
            )
            .unwrap();
        }
        // The oldest plan is the live admission gate.
        tx.execute(
            "INSERT INTO applied_admissions (id, plan_id, applied_at, model_id, \
             model_revision, plan_digest, execution_class, backend, gpu_layers, \
             slots, context_limit_tokens, kv_format) \
             VALUES (1, 'plan-00000', 't', 'm', 'r', 'd', 'c', 'b', 0, 1, 4096, 'q4_0')",
            [],
        )
        .unwrap();
        PlanHistoryStore::prune_oldest(&tx).unwrap();
        let survives: i64 = tx
            .query_row(
                "SELECT COUNT(*) FROM plans WHERE plan_id = 'plan-00000'",
                [],
                |row| row.get(0),
            )
            .unwrap();
        assert_eq!(survives, 1, "the applied plan must not be pruned");
        // Retention is still enforced over the non-active plans: cap plans
        // remain in total (1024 non-active + 1 exempt active).
        let count: i64 = tx
            .query_row("SELECT COUNT(*) FROM plans", [], |row| row.get(0))
            .unwrap();
        assert_eq!(count, MAX_PLANS_RETAINED + 1);
        tx.commit().unwrap();
    }

    /// A history at or below the cap is never pruned.
    #[test]
    fn pruning_below_the_cap_deletes_nothing() {
        let store = PlanHistoryStore::open_in_memory();
        let tx = store.connection.unchecked_transaction().unwrap();
        for i in 0..3 {
            tx.execute(
                "INSERT INTO plans (plan_id, created_at, model_id, model_revision, \
                 execution_class, backend, limiting_resource, plan_digest, plan_json) \
                 VALUES (?1, 't', 'm', 'r', 'c', 'b', NULL, 'd', '{}')",
                params![format!("plan-{i}")],
            )
            .unwrap();
        }
        PlanHistoryStore::prune_oldest(&tx).unwrap();
        let count: i64 = tx
            .query_row("SELECT COUNT(*) FROM plans", [], |row| row.get(0))
            .unwrap();
        assert_eq!(count, 3);
        tx.commit().unwrap();
    }
}
