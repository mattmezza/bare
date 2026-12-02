CREATE TABLE bare_audit (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    at INTEGER NOT NULL CHECK (at >= 0),
    actor INTEGER NOT NULL CHECK (actor IN (0, 1, 2)),
    actor_id INTEGER NOT NULL CHECK ((actor = 1 AND actor_id > 0) OR (actor != 1 AND actor_id = 0)),
    workspace TEXT NOT NULL CHECK (length(workspace) <= 64),
    action TEXT NOT NULL CHECK (length(action) BETWEEN 1 AND 64),
    target TEXT NOT NULL CHECK (length(target) BETWEEN 1 AND 64)
) STRICT;
CREATE INDEX audit_workspace_id ON bare_audit(workspace, id DESC);
CREATE INDEX audit_action_id ON bare_audit(action, id DESC);
CREATE INDEX audit_workspace_action_id ON bare_audit(workspace, action, id DESC);
