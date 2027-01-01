-- 用户和空间历史身份保持外键；任务与离线 maintenance_runs 无关。
CREATE TABLE account_deletions (
 user_id TEXT PRIMARY KEY REFERENCES users(id),
 actor_id TEXT NOT NULL REFERENCES users(id),
 request_id TEXT NOT NULL CHECK(anof_uuid(request_id)),
 accepted_at INTEGER NOT NULL CHECK(typeof(accepted_at)='integer'),
 updated_at INTEGER NOT NULL CHECK(typeof(updated_at)='integer' AND updated_at>=accepted_at),
 state INTEGER NOT NULL CHECK(state IN (0,1,2)),
 phase INTEGER NOT NULL CHECK(phase IN (0,1,2,3)),
 reason INTEGER CHECK(reason IN (0,1)),
 revision INTEGER NOT NULL CHECK(typeof(revision)='integer' AND revision>=1),
 CHECK((state=2 AND phase=3 AND reason IS NULL) OR (state=0 AND phase<3 AND reason IS NULL) OR (state=1 AND phase<3 AND reason IS NOT NULL))
);
CREATE INDEX deletion_listing ON account_deletions(accepted_at DESC,user_id ASC);
CREATE INDEX deletion_state_listing ON account_deletions(state,accepted_at DESC,user_id ASC);
CREATE INDEX deletion_unfinished ON account_deletions(user_id) WHERE state<>2;
CREATE INDEX deletion_uploads ON uploads(user_id,id) WHERE state<5 OR cleanup_pending=1;
CREATE TRIGGER deletion_identity BEFORE UPDATE ON account_deletions
WHEN NEW.user_id<>OLD.user_id OR NEW.actor_id<>OLD.actor_id OR NEW.request_id<>OLD.request_id OR NEW.accepted_at<>OLD.accepted_at
 OR NEW.revision<>OLD.revision+1 OR NEW.updated_at<OLD.updated_at OR OLD.state=2
BEGIN SELECT RAISE(ABORT,'deletion identity is immutable'); END;
CREATE TRIGGER deletion_no_delete BEFORE DELETE ON account_deletions
BEGIN SELECT RAISE(ABORT,'deletion evidence is permanent'); END;
CREATE TRIGGER user_lifecycle BEFORE UPDATE OF lifecycle ON users
WHEN NEW.lifecycle<>OLD.lifecycle AND NOT ((OLD.lifecycle=0 AND NEW.lifecycle=1) OR (OLD.lifecycle=1 AND NEW.lifecycle=2))
BEGIN SELECT RAISE(ABORT,'invalid account lifecycle'); END;
CREATE TABLE deletion_audit_events (
 sequence INTEGER PRIMARY KEY AUTOINCREMENT CHECK(sequence>0),
 user_id TEXT NOT NULL REFERENCES users(id),
 actor_id TEXT NOT NULL REFERENCES users(id),
 request_id TEXT NOT NULL CHECK(anof_uuid(request_id)),
 kind INTEGER NOT NULL CHECK(kind IN (0,1)),
 occurred_at INTEGER NOT NULL CHECK(typeof(occurred_at)='integer'),
 UNIQUE(user_id,kind)
);
CREATE INDEX deletion_audit_expiry ON deletion_audit_events(occurred_at,sequence);
CREATE TRIGGER upload_active_space_insert BEFORE INSERT ON uploads
WHEN NEW.state<5 AND NOT EXISTS(SELECT 1 FROM spaces WHERE id=NEW.space_id)
BEGIN SELECT RAISE(ABORT,'active upload requires active space'); END;
CREATE TRIGGER upload_active_space_update BEFORE UPDATE ON uploads
WHEN NEW.state<5 AND NOT EXISTS(SELECT 1 FROM spaces WHERE id=NEW.space_id)
BEGIN SELECT RAISE(ABORT,'active upload requires active space'); END;
CREATE TRIGGER node_registered_creator BEFORE INSERT ON nodes
WHEN EXISTS(SELECT 1 FROM users WHERE id=NEW.created_by AND lifecycle<>0)
BEGIN SELECT RAISE(ABORT,'creator has exited'); END;
CREATE TRIGGER upload_registered_creator BEFORE INSERT ON uploads
WHEN EXISTS(SELECT 1 FROM users WHERE id=NEW.user_id AND lifecycle<>0)
BEGIN SELECT RAISE(ABORT,'upload owner has exited'); END;
CREATE TRIGGER upload_no_late_publish BEFORE UPDATE ON uploads
WHEN NEW.state=5 AND OLD.state<>5 AND EXISTS(SELECT 1 FROM users WHERE id=NEW.user_id AND lifecycle<>0)
BEGIN SELECT RAISE(ABORT,'upload owner has exited'); END;
