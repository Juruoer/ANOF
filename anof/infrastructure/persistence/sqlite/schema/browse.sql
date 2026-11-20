-- 随 schema 6 新建；不是对已有实例的升级脚本。
CREATE TABLE upload_history_visibility (
    upload_id TEXT PRIMARY KEY REFERENCES uploads(id) ON DELETE CASCADE,
    hidden_at INTEGER NOT NULL CHECK(typeof(hidden_at)='integer')
);
CREATE TRIGGER upload_history_valid_insert BEFORE INSERT ON upload_history_visibility
WHEN NOT EXISTS(SELECT 1 FROM uploads WHERE id=NEW.upload_id AND state IN (5,6,7,8)
                AND terminal_at IS NOT NULL AND terminal_at<=NEW.hidden_at)
BEGIN SELECT RAISE(ABORT,'invalid upload history'); END;
CREATE TRIGGER upload_history_immutable BEFORE UPDATE ON upload_history_visibility
BEGIN SELECT RAISE(ABORT,'immutable upload history'); END;
CREATE TRIGGER upload_history_state BEFORE UPDATE ON uploads
WHEN EXISTS(SELECT 1 FROM upload_history_visibility WHERE upload_id=OLD.id
            AND (NEW.state NOT IN (5,6,7,8) OR NEW.terminal_at IS NULL OR NEW.terminal_at>hidden_at))
BEGIN SELECT RAISE(ABORT,'invalid upload history state'); END;
CREATE TABLE trash_paths (
    trash_id TEXT PRIMARY KEY REFERENCES trash_entries(id) ON DELETE CASCADE,
    segments TEXT NOT NULL CHECK(typeof(segments)='text' AND
        length(CAST(segments AS BLOB))<=196865 AND json_valid(segments))
);
CREATE TRIGGER trash_paths_valid_insert BEFORE INSERT ON trash_paths
WHEN json_type(NEW.segments)<>'array' OR json_array_length(NEW.segments) NOT BETWEEN 1 AND 128
 OR EXISTS(SELECT 1 FROM json_each(NEW.segments) WHERE type<>'text' OR NOT anof_node_name(value))
 OR NOT EXISTS(SELECT 1 FROM trash_entries WHERE id=NEW.trash_id
               AND original_name=json_extract(NEW.segments,'$[#-1]'))
BEGIN SELECT RAISE(ABORT,'invalid historical path'); END;
CREATE TRIGGER trash_paths_immutable BEFORE UPDATE ON trash_paths
BEGIN SELECT RAISE(ABORT,'immutable historical path'); END;
CREATE TABLE browse_audit_events (
    sequence INTEGER PRIMARY KEY,
    request_id TEXT NOT NULL CHECK(anof_uuid(request_id)),
    actor_id TEXT NOT NULL REFERENCES users(id),
    upload_id TEXT NOT NULL CHECK(anof_uuid(upload_id)),
    occurred_at INTEGER NOT NULL CHECK(typeof(occurred_at)='integer')
);
CREATE INDEX browse_audit_expiry ON browse_audit_events(occurred_at,sequence);
CREATE INDEX nodes_browse_created ON nodes(space_id,created_at,id) WHERE trashed=0;
CREATE INDEX nodes_browse_updated ON nodes(space_id,updated_at,id) WHERE trashed=0;
CREATE INDEX uploads_browse_name ON uploads(user_id,name COLLATE BINARY,id);
CREATE INDEX uploads_browse_size ON uploads(user_id,length,id);
