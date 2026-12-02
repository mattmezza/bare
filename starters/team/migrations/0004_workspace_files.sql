CREATE TABLE workspace_files (
    workspace TEXT NOT NULL REFERENCES workspaces(slug),
    slug TEXT NOT NULL,
    storage_key TEXT NOT NULL UNIQUE,
    author_id INTEGER NOT NULL REFERENCES users(id),
    bytes INTEGER NOT NULL CHECK (bytes >= 0),
    PRIMARY KEY (workspace, slug)
) STRICT;
