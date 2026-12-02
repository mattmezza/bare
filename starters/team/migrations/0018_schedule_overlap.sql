ALTER TABLE bare_jobs ADD COLUMN schedule_name TEXT REFERENCES bare_schedules(name);
ALTER TABLE bare_schedules ADD COLUMN overlap_skips INTEGER NOT NULL DEFAULT 0 CHECK (overlap_skips >= 0);
CREATE UNIQUE INDEX bare_jobs_one_active_occurrence ON bare_jobs(schedule_name)
    WHERE schedule_name IS NOT NULL AND state IN ('pending','running');
