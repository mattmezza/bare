CREATE TABLE workspace_quotas (
    workspace TEXT PRIMARY KEY REFERENCES workspaces(slug) ON DELETE CASCADE,
    issues INTEGER NOT NULL CHECK (issues >= -1),
    files INTEGER NOT NULL CHECK (files >= -1),
    file_bytes INTEGER NOT NULL CHECK (file_bytes >= -1)
) STRICT;

CREATE TABLE rollout_flags (
    name TEXT PRIMARY KEY,
    basis_points INTEGER NOT NULL CHECK (basis_points BETWEEN 0 AND 10000)
) STRICT;

CREATE TABLE workspace_flag_overrides (
    workspace TEXT NOT NULL REFERENCES workspaces(slug) ON DELETE CASCADE,
    flag TEXT NOT NULL REFERENCES rollout_flags(name) ON DELETE CASCADE,
    enabled INTEGER NOT NULL CHECK (enabled IN (0, 1)),
    PRIMARY KEY (workspace, flag)
) STRICT;
