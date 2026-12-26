CREATE TABLE content_binding (
    singleton INTEGER PRIMARY KEY CHECK(singleton=1) REFERENCES instance_settings(singleton),
    format INTEGER NOT NULL UNIQUE CHECK(format IN (0,1)),
    key_id TEXT CHECK((format=0 AND key_id IS NULL) OR (format=1 AND key_id IS NOT NULL AND length(key_id)=64 AND key_id NOT GLOB '*[^0-9a-f]*'))
) STRICT;
CREATE TRIGGER binding_immutable BEFORE UPDATE ON content_binding BEGIN SELECT RAISE(ABORT,'immutable content binding'); END;
CREATE TABLE contents (
    id TEXT PRIMARY KEY CHECK(anof_uuid(id)),
    format INTEGER NOT NULL REFERENCES content_binding(format),
    length INTEGER NOT NULL CHECK(length BETWEEN 0 AND 1099511627776),
    confirmed INTEGER NOT NULL CHECK(confirmed BETWEEN 0 AND length),
    slot INTEGER NOT NULL CHECK(slot BETWEEN 0 AND 2),
    seal BLOB CHECK(seal IS NULL OR (length(seal)=32 AND confirmed=length)),
    sealed_hash TEXT GENERATED ALWAYS AS (lower(hex(seal))) VIRTUAL,
    upload_id TEXT UNIQUE REFERENCES uploads(id) DEFERRABLE INITIALLY DEFERRED,
    blob_id TEXT UNIQUE REFERENCES blobs(id) DEFERRABLE INITIALLY DEFERRED,
    reserved INTEGER NOT NULL CHECK(reserved=CASE WHEN format=0 THEN length ELSE
        176+length+64*((length+32767)/32768)+CASE WHEN length<=1 THEN 0 ELSE 40+min(32767,length-1) END END),
    CHECK((slot<>0)=(format=1 AND confirmed<length AND confirmed%32768<>0)),
    CHECK((upload_id IS NULL)<>(blob_id IS NULL) AND (blob_id IS NULL OR seal IS NOT NULL)),
    UNIQUE(upload_id, length, confirmed, sealed_hash), UNIQUE(blob_id,id,format,length,seal)
) STRICT;
CREATE TABLE content_versions (
    content_id TEXT NOT NULL REFERENCES contents(id) ON DELETE CASCADE,
    page INTEGER NOT NULL CHECK(page BETWEEN 0 AND 262143),
    versions BLOB NOT NULL CHECK(length(versions) BETWEEN 24 AND 3072 AND length(versions)%24=0),
    PRIMARY KEY(content_id,page)
) STRICT, WITHOUT ROWID;
CREATE TRIGGER blob_content_immutable BEFORE UPDATE OF content_id,content_format ON blobs
BEGIN SELECT RAISE(ABORT,'immutable content identity'); END;
