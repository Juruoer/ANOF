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
CREATE INDEX browse_audit_expiry ON browse_audit_events(occurred_at,sequence);
CREATE INDEX nodes_browse_created ON nodes(space_id,created_at,id) WHERE trashed=0;
CREATE INDEX nodes_browse_updated ON nodes(space_id,updated_at,id) WHERE trashed=0;
CREATE INDEX uploads_browse_name ON uploads(user_id,name COLLATE BINARY,id);
CREATE INDEX uploads_browse_size ON uploads(user_id,length,id);
