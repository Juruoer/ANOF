CREATE TABLE invites
(
    id         TEXT COLLATE BINARY NOT NULL PRIMARY KEY CHECK (anof_uuid(id)),
    token_hash BLOB                NOT NULL UNIQUE CHECK (typeof(token_hash) = 'blob' AND length(token_hash) = 32),
    created_by TEXT COLLATE BINARY NOT NULL REFERENCES users (id),
    created_at INTEGER             NOT NULL CHECK (typeof(created_at) = 'integer'),
    expires_at INTEGER             NOT NULL CHECK (typeof(expires_at) = 'integer'),
    max_uses   INTEGER             NOT NULL CHECK (typeof(max_uses) = 'integer' AND max_uses BETWEEN 1 AND 10000),
    used_count INTEGER             NOT NULL CHECK (typeof(used_count) = 'integer' AND used_count BETWEEN 0 AND max_uses),
    revoked_at INTEGER CHECK (revoked_at IS NULL OR typeof(revoked_at) = 'integer'),
    sealed_token BLOB NOT NULL CHECK(typeof(sealed_token)='blob' AND length(sealed_token)=96 AND substr(sealed_token,1,1)=x'01'),
    CHECK (revoked_at IS NULL OR revoked_at>=created_at),
    CHECK (expires_at > created_at AND
           (created_at > 9223372036854775807 - 2592000000000 OR expires_at <= created_at + 2592000000000))
);
CREATE INDEX invites_created ON invites (created_at, id);
CREATE INDEX invites_recent ON invites (created_at DESC, id ASC);
CREATE TRIGGER invites_creator_insert
    BEFORE INSERT
    ON invites
    WHEN NEW.used_count<>0 OR NEW.revoked_at IS NOT NULL OR NOT EXISTS (SELECT 1
                     FROM users
                     WHERE id = NEW.created_by
                       AND role = 1
                       AND enabled = 1)
BEGIN
    SELECT RAISE(ABORT, 'invite requires administrator');
END;
CREATE TRIGGER invites_identity_update
    BEFORE UPDATE
    ON invites
    WHEN NEW.id <> OLD.id OR NEW.token_hash <> OLD.token_hash OR NEW.created_by <> OLD.created_by
        OR NEW.created_at <> OLD.created_at OR NEW.expires_at <> OLD.expires_at OR NEW.max_uses <> OLD.max_uses
        OR NEW.sealed_token IS NOT OLD.sealed_token
        OR NEW.used_count < OLD.used_count OR (OLD.revoked_at IS NOT NULL AND NEW.revoked_at IS NOT OLD.revoked_at)
BEGIN
    SELECT RAISE(ABORT, 'invite identity is immutable');
END;

-- 原键可比上传行存活更久，因此 upload_id 不引用 uploads。
CREATE TABLE upload_deletions (
    upload_id TEXT NOT NULL PRIMARY KEY CHECK(anof_uuid(upload_id)),
    user_id TEXT NOT NULL REFERENCES users(id),
    client_upload_id TEXT NOT NULL CHECK(anof_uuid(client_upload_id)),
    deleted_at INTEGER NOT NULL CHECK(typeof(deleted_at)='integer'),
    forget_after INTEGER NOT NULL CHECK(typeof(forget_after)='integer'),
    UNIQUE(user_id,client_upload_id)
);
CREATE INDEX upload_deletions_expiry ON upload_deletions(forget_after,upload_id);
CREATE INDEX upload_deletions_owner ON upload_deletions(user_id,upload_id);
CREATE TRIGGER deletion_matches_history BEFORE INSERT ON upload_deletions
WHEN NOT EXISTS(SELECT 1 FROM uploads u WHERE u.id=NEW.upload_id AND u.user_id=NEW.user_id
                AND u.client_upload_id=NEW.client_upload_id AND u.state>=5
                AND u.terminal_at<=NEW.deleted_at AND u.forget_after=NEW.forget_after)
BEGIN SELECT RAISE(ABORT,'invalid deletion evidence'); END;
CREATE TRIGGER immutable_upload_deletion BEFORE UPDATE ON upload_deletions
BEGIN SELECT RAISE(ABORT,'immutable deletion evidence'); END;
CREATE TRIGGER deletion_requires_cleanup BEFORE DELETE ON upload_deletions
WHEN EXISTS(SELECT 1 FROM uploads WHERE id=OLD.upload_id)
BEGIN SELECT RAISE(ABORT,'upload still present'); END;
CREATE TRIGGER deleted_upload_key BEFORE INSERT ON uploads
WHEN EXISTS(SELECT 1 FROM upload_deletions WHERE upload_id=NEW.id OR
            (user_id=NEW.user_id AND client_upload_id=NEW.client_upload_id))
BEGIN SELECT RAISE(ABORT,'deleted upload key'); END;
CREATE TRIGGER deleted_upload_cleanup BEFORE UPDATE ON uploads
WHEN EXISTS(SELECT 1 FROM upload_deletions WHERE upload_id=OLD.id)
 AND (NEW.state<>OLD.state OR NEW.terminal_at IS NOT OLD.terminal_at OR NEW.cleanup_pending<>0 OR OLD.cleanup_pending<>1)
BEGIN SELECT RAISE(ABORT,'invalid deleted upload transition'); END;

CREATE TABLE browse_audit_events (
    sequence INTEGER PRIMARY KEY,
    request_id TEXT NOT NULL CHECK(anof_uuid(request_id)),
    actor_id TEXT NOT NULL REFERENCES users(id),
    upload_id TEXT NOT NULL CHECK(anof_uuid(upload_id)),
    action TEXT NOT NULL CHECK(action='upload_history_deleted'),
    occurred_at INTEGER NOT NULL CHECK(typeof(occurred_at)='integer')
);
-- 清理回执按旧代次更新成功后立即移除残行，外键在同一事务末尾检查内容归属。
CREATE TRIGGER deleted_upload_cleaned AFTER UPDATE OF cleanup_pending ON uploads
WHEN OLD.cleanup_pending=1 AND NEW.cleanup_pending=0 AND EXISTS(
    SELECT 1 FROM upload_deletions WHERE upload_id=OLD.id)
BEGIN DELETE FROM uploads WHERE id=OLD.id; END;
