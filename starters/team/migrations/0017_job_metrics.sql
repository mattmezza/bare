CREATE TABLE bare_job_metrics (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    retried INTEGER NOT NULL DEFAULT 0 CHECK (retried >= 0),
    failed INTEGER NOT NULL DEFAULT 0 CHECK (failed >= 0)
) STRICT;

INSERT INTO bare_job_metrics(id) VALUES (1);

CREATE TRIGGER bare_job_metrics_retry AFTER UPDATE OF attempts ON bare_jobs
WHEN NEW.attempts > 1 AND NEW.attempts > OLD.attempts
BEGIN
    UPDATE bare_job_metrics SET retried = retried + 1 WHERE id = 1;
END;

CREATE TRIGGER bare_job_metrics_fail AFTER UPDATE OF state ON bare_jobs
WHEN NEW.state = 'failed' AND OLD.state <> 'failed'
BEGIN
    UPDATE bare_job_metrics SET failed = failed + 1 WHERE id = 1;
END;
