ALTER TABLE workspace_files ADD COLUMN backend TEXT NOT NULL DEFAULT 'local'
  CHECK (backend IN ('local', 's3'));
CREATE UNIQUE INDEX workspace_file_cleanup ON bare_jobs(payload)
  WHERE kind = 'workspace_s3_delete' AND state IN ('pending', 'running');
