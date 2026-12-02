CREATE TABLE bare_schedules (
    name TEXT PRIMARY KEY NOT NULL,
    interval_seconds INTEGER NOT NULL CHECK (interval_seconds BETWEEN 1 AND 31622400),
    offset_seconds INTEGER NOT NULL CHECK (offset_seconds >= 0 AND offset_seconds < interval_seconds),
    next_at INTEGER NOT NULL CHECK (next_at >= 0),
    last_scheduled_at INTEGER,
    missed_runs INTEGER NOT NULL DEFAULT 0 CHECK (missed_runs >= 0)
) STRICT;
