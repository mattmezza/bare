CREATE TABLE workspace_exports (
    id TEXT PRIMARY KEY,
    workspace TEXT NOT NULL REFERENCES workspaces(slug),
    requested_by INTEGER NOT NULL REFERENCES users(id),
    expires_at INTEGER NOT NULL,
    ready INTEGER NOT NULL DEFAULT 0 CHECK (ready IN (0, 1))
) STRICT;

CREATE INDEX workspace_exports_expiry ON workspace_exports(expires_at, id);
CREATE UNIQUE INDEX workspace_export_job ON bare_jobs(payload) WHERE kind = 'workspace_export';
CREATE INDEX sessions_expiry ON sessions(expires_at);
CREATE INDEX invitations_expiry ON invitations(expires_at);
CREATE INDEX api_tokens_expiry ON api_tokens(expires_at);
