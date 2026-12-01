CREATE TABLE users (
    id INTEGER PRIMARY KEY,
    email TEXT NOT NULL
) STRICT;

CREATE TABLE accounts (
    issuer TEXT NOT NULL,
    subject TEXT NOT NULL,
    user_id INTEGER NOT NULL REFERENCES users(id),
    PRIMARY KEY (issuer, subject)
) STRICT;

CREATE TABLE workspaces (
    slug TEXT PRIMARY KEY,
    name TEXT NOT NULL
) STRICT;

CREATE TABLE memberships (
    workspace TEXT NOT NULL REFERENCES workspaces(slug),
    user_id INTEGER NOT NULL REFERENCES users(id),
    role TEXT NOT NULL CHECK (role IN ('owner', 'admin', 'member')),
    PRIMARY KEY (workspace, user_id)
) STRICT;

CREATE UNIQUE INDEX one_workspace_owner ON memberships(workspace) WHERE role = 'owner';

CREATE TABLE invitations (
    digest TEXT PRIMARY KEY,
    workspace TEXT NOT NULL REFERENCES workspaces(slug),
    email TEXT NOT NULL COLLATE NOCASE,
    role TEXT NOT NULL CHECK (role IN ('admin', 'member')),
    expires_at INTEGER NOT NULL
) STRICT;

CREATE TABLE sessions (
    digest TEXT PRIMARY KEY,
    user_id INTEGER NOT NULL REFERENCES users(id),
    csrf TEXT NOT NULL,
    expires_at INTEGER NOT NULL
) STRICT;

CREATE TABLE api_tokens (
    digest TEXT PRIMARY KEY,
    user_id INTEGER NOT NULL REFERENCES users(id),
    workspace TEXT NOT NULL REFERENCES workspaces(slug),
    expires_at INTEGER NOT NULL
) STRICT;

CREATE TABLE issues (
    workspace TEXT NOT NULL REFERENCES workspaces(slug),
    slug TEXT NOT NULL,
    author_id INTEGER NOT NULL REFERENCES users(id),
    title TEXT NOT NULL CHECK (length(title) > 0),
    private INTEGER NOT NULL CHECK (private IN (0, 1)),
    status TEXT NOT NULL CHECK (status IN ('draft', 'open')),
    PRIMARY KEY (workspace, slug)
) STRICT;

CREATE TABLE bare_jobs (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    kind TEXT NOT NULL,
    payload TEXT NOT NULL,
    locale TEXT NOT NULL,
    available_at INTEGER NOT NULL,
    max_attempts INTEGER NOT NULL CHECK (max_attempts BETWEEN 1 AND 30),
    attempts INTEGER NOT NULL DEFAULT 0,
    lease_until INTEGER NOT NULL DEFAULT 0,
    state TEXT NOT NULL DEFAULT 'pending' CHECK (state IN ('pending', 'running', 'done', 'failed'))
) STRICT;

CREATE INDEX jobs_pending ON bare_jobs(available_at, id) WHERE state = 'pending';
CREATE INDEX jobs_running ON bare_jobs(lease_until, id) WHERE state = 'running';
