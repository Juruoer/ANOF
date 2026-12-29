-- 仅在线库持有绑定。历史使用稳定标识，不阻止节点清理。
CREATE TABLE share_key (
 singleton INTEGER PRIMARY KEY CHECK(singleton=1),
 key_id BLOB NOT NULL CHECK(typeof(key_id)='blob' AND length(key_id)=32)
);
CREATE TABLE shares (
 id TEXT PRIMARY KEY NOT NULL CHECK(anof_uuid(id)),
 owner TEXT NOT NULL CHECK(anof_uuid(owner)),
 client_id TEXT NOT NULL CHECK(anof_uuid(client_id)),
 node_id TEXT NOT NULL CHECK(anof_uuid(node_id)),
 name TEXT NOT NULL CHECK(anof_node_name(name)),
 kind INTEGER NOT NULL CHECK(kind IN (0,1)),
 created_at INTEGER NOT NULL,
 expires_at INTEGER NOT NULL CHECK(expires_at>created_at AND expires_at-created_at BETWEEN 86400000000 AND 315360000000000 AND (expires_at-created_at)%86400000000=0),
 protected INTEGER NOT NULL CHECK(protected IN (0,1)),
 reason INTEGER CHECK(reason IN (1,2,3)),
 invalid_at INTEGER,
 visits INTEGER NOT NULL DEFAULT 0 CHECK(visits>=0),
 downloads INTEGER NOT NULL DEFAULT 0 CHECK(downloads>=0),
 origin INTEGER NOT NULL DEFAULT 0 CHECK(origin IN (0,1,2)),
 credential_id TEXT GENERATED ALWAYS AS (CASE WHEN origin=0 THEN id END) VIRTUAL,
 UNIQUE(owner,client_id),
 CHECK((reason IS NULL)=(invalid_at IS NULL)),
 CHECK(reason IS NULL OR (reason=2 AND invalid_at=expires_at) OR (reason<>2 AND invalid_at>=created_at AND invalid_at<expires_at)),
 CHECK(origin<>2 OR reason IS NOT NULL),
 CHECK(origin<>0 OR reason IS NOT 3),
 FOREIGN KEY(credential_id,protected) REFERENCES share_credentials(id,protected) DEFERRABLE INITIALLY DEFERRED
) STRICT;
CREATE TABLE share_credentials (
 id TEXT PRIMARY KEY REFERENCES shares(id) ON DELETE CASCADE,
 digest BLOB NOT NULL UNIQUE CHECK(length(digest)=32),
 sealed BLOB NOT NULL CHECK(length(sealed)=84 AND substr(sealed,1,1)=x'01'),
 password_hash TEXT CHECK(password_hash IS NULL OR (length(password_hash) BETWEEN 1 AND 256 AND password_hash GLOB '$argon2id$*')),
 protected INTEGER GENERATED ALWAYS AS (password_hash IS NOT NULL) STORED,
 UNIQUE(id,protected)
) STRICT;
CREATE INDEX users_registered ON users(id) WHERE lifecycle=0;
CREATE INDEX shares_owner_page ON shares(owner,created_at DESC,id);
CREATE INDEX shares_active_owner ON shares(owner,expires_at) WHERE reason IS NULL;
CREATE INDEX shares_expiry ON shares(expires_at,id) WHERE reason IS NULL;
CREATE INDEX shares_node ON shares(node_id) WHERE reason IS NULL;
CREATE INDEX shares_history ON shares(invalid_at,id) WHERE invalid_at IS NOT NULL;
CREATE TRIGGER share_identity BEFORE UPDATE ON shares
WHEN NEW.id<>OLD.id OR NEW.owner<>OLD.owner OR NEW.client_id<>OLD.client_id OR NEW.node_id<>OLD.node_id
 OR NEW.name<>OLD.name OR NEW.kind<>OLD.kind OR NEW.created_at<>OLD.created_at OR NEW.expires_at<>OLD.expires_at
 OR NEW.protected<>OLD.protected OR (OLD.reason IS NOT NULL AND (NEW.reason IS NOT OLD.reason OR NEW.invalid_at IS NOT OLD.invalid_at))
 OR (NEW.origin<>OLD.origin AND NOT (NEW.origin=1 OR (OLD.origin=1 AND NEW.origin=2)))
BEGIN SELECT RAISE(ABORT,'immutable share'); END;
CREATE TRIGGER share_credentials_immutable BEFORE UPDATE ON share_credentials
BEGIN SELECT RAISE(ABORT,'immutable share credentials'); END;
CREATE TRIGGER share_credentials_original BEFORE INSERT ON share_credentials
WHEN NOT EXISTS(SELECT 1 FROM shares WHERE id=NEW.id AND origin=0)
BEGIN SELECT RAISE(ABORT,'invalid share origin'); END;
-- 回收操作对每个成员设置 trashed。以节点索引撤销，恢复、改名、复制不触碰历史。
CREATE TRIGGER shares_trash AFTER UPDATE OF trashed ON nodes WHEN NEW.trashed=1 AND OLD.trashed=0
BEGIN
 UPDATE shares SET reason=CASE WHEN expires_at<=NEW.updated_at THEN 2 ELSE 1 END,
 invalid_at=min(expires_at,max(created_at,NEW.updated_at)) WHERE node_id=NEW.id AND reason IS NULL;
END;
CREATE TRIGGER shares_owner_deletion AFTER UPDATE OF lifecycle ON users WHEN OLD.lifecycle=0 AND NEW.lifecycle<>0
BEGIN
 UPDATE shares SET reason=CASE WHEN expires_at<=NEW.updated_at THEN 2 ELSE 1 END,
 invalid_at=min(expires_at,max(created_at,NEW.updated_at)) WHERE owner=NEW.id AND reason IS NULL;
END;
CREATE TRIGGER shares_no_active_delete BEFORE DELETE ON nodes
WHEN EXISTS(SELECT 1 FROM shares WHERE node_id=OLD.id AND reason IS NULL)
BEGIN SELECT RAISE(ABORT,'active share'); END;
CREATE TABLE share_audit_events (
 sequence INTEGER PRIMARY KEY,
 actor_id TEXT NOT NULL CHECK(anof_uuid(actor_id)),
 request_id TEXT NOT NULL CHECK(anof_uuid(request_id)),
 share_id TEXT NOT NULL CHECK(anof_uuid(share_id)),
 action TEXT NOT NULL CHECK(action IN ('share_created','share_revealed','share_revoked','share_deleted')),
 occurred_at INTEGER NOT NULL
) STRICT;
CREATE INDEX share_audit_expiry ON share_audit_events(occurred_at,sequence);
