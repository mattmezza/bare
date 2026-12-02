CREATE TABLE bare_job_traces (
    job_id INTEGER PRIMARY KEY REFERENCES bare_jobs(id) ON DELETE CASCADE,
    traceparent TEXT NOT NULL CHECK (length(traceparent) = 55)
) STRICT;
