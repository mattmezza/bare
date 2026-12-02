ALTER TABLE workspace_files ADD COLUMN review_state TEXT NOT NULL DEFAULT 'ready'
  CHECK (review_state IN ('pending','ready','rejected'));
ALTER TABLE workspace_files ADD COLUMN preview_state TEXT NOT NULL DEFAULT 'none'
  CHECK (preview_state IN ('none','queued','ready','unsupported','capacity'));
CREATE INDEX workspace_files_pending_review ON workspace_files(workspace,slug) WHERE review_state='pending';

CREATE TABLE workspace_file_previews (
    workspace TEXT NOT NULL,
    slug TEXT NOT NULL,
    png BLOB NOT NULL CHECK (length(png) BETWEEN 1 AND 196608),
    PRIMARY KEY (workspace,slug),
    FOREIGN KEY (workspace,slug) REFERENCES workspace_files(workspace,slug) ON DELETE CASCADE
) STRICT;
