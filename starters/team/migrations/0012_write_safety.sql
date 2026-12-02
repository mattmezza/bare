ALTER TABLE issues ADD COLUMN revision TEXT NOT NULL DEFAULT ''
  CHECK (revision = '' OR (length(revision) = 32 AND revision NOT GLOB '*[^0-9a-f]*'));
UPDATE issues SET revision = lower(hex(randomblob(16)));
CREATE TRIGGER issue_initial_revision AFTER INSERT ON issues WHEN NEW.revision = ''
BEGIN
  UPDATE issues SET revision = lower(hex(randomblob(16))) WHERE rowid = NEW.rowid;
END;
CREATE TRIGGER issue_bump_revision AFTER UPDATE OF workspace,slug,title,status,author_id,private,priority ON issues
BEGIN
  UPDATE issues SET revision = lower(hex(randomblob(16))) WHERE rowid = NEW.rowid;
END;

CREATE TABLE bare_idempotency (
    scope TEXT NOT NULL,
    key TEXT NOT NULL,
    fingerprint BLOB NOT NULL CHECK (length(fingerprint) = 32),
    result BLOB NOT NULL CHECK (length(result) <= 2048),
    expires_at INTEGER NOT NULL,
    PRIMARY KEY (scope, key)
) STRICT;
CREATE INDEX bare_idempotency_expires ON bare_idempotency(expires_at);
