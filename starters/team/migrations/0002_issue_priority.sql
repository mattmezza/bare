ALTER TABLE issues ADD COLUMN priority INTEGER NOT NULL DEFAULT 0;
UPDATE issues SET priority = 1 WHERE status = 'open';
