CREATE TABLE bare_rate_windows (
    bucket TEXT NOT NULL,
    actor_key BLOB NOT NULL,
    expires_ms INTEGER NOT NULL,
    used INTEGER NOT NULL,
    PRIMARY KEY (bucket, actor_key)
) STRICT;
CREATE INDEX bare_rate_expires ON bare_rate_windows(bucket, expires_ms);
