#!/usr/bin/env python3
"""Check deployment diagnostics and concurrent recurring jobs through the starter CLI."""

from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import time


def exercise(app, folder):
    database = folder / "local.db"
    environment = {name: value for name, value in os.environ.items() if not name.startswith("BARE_")}
    environment.update(BARE_DB=str(database))

    def cli(*args, expected=0, **overrides):
        run = subprocess.run([app, *args], env=dict(environment, **overrides), cwd=folder,
                             capture_output=True, text=True, timeout=10)
        assert run.returncode == expected, (args, run.returncode, run.stdout, run.stderr)
        return run.stdout + run.stderr

    assert "database fail" in cli("doctor", expected=1)
    assert not database.exists()
    with sqlite3.connect(database) as db:
        db.execute("PRAGMA user_version=1")
    assert "pending 0011_audit" in cli("doctor", expected=1)
    cli("migrate", "apply")
    image = {"BARE_STANDALONE": "1", "BARE_LISTEN": "0.0.0.0:8080"}
    assert "0011_audit" in cli("migrate", "status", **image)
    assert "requires BARE_HOST and BARE_ORIGIN" in cli("doctor", expected=1, **image)
    assert "database ok" in cli("doctor")
    assert "BARE_ORIGIN" in cli("doctor", expected=2, BARE_ORIGIN="https://example.test/unexpected-path")
    assert "BARE_FILE_DIR" in cli("doctor", expected=1, BARE_FILE_DIR=str(folder / "missing"))
    assert "BARE_EXPORT_DIR" in cli("doctor", expected=1, BARE_SCHEDULE_RETENTION="1")
    bad = cli("doctor", expected=1, BARE_ACCOUNT_LINK="1")
    assert "OIDC fail" in bad
    broker_secret = "never-print-this-staging-credential"
    diagnosis = cli("doctor", BARE_OIDC_ISSUER="https://identity.example.test", BARE_BROKER_KEY=broker_secret,
                    BARE_HOST="issues.example.test", BARE_ORIGIN="https://issues.example.test", BARE_ACCOUNT_LINK="1")
    assert broker_secret not in diagnosis
    assert "https://issues.example.test/oauth2/callback" in diagnosis
    assert "https://issues.example.test/oauth2-link/callback" in diagnosis

    cli("bootstrap", "acme", "Acme", "https://identity.example.test", "demo", "person@example.test")
    token = cli("token", "acme", "1").strip()
    events = cli("audit", "acme", "token.issued")
    assert "operator\t0\tacme\ttoken.issued\t1" in events
    assert token not in events and hashlib.sha256(token.encode()).hexdigest() not in events
    assert cli("audit", "other", "token.issued") == ""

    exports = folder / "exports"
    exports.mkdir(mode=0o700)
    environment.update(BARE_SCHEDULE_RETENTION="1", BARE_EXPORT_DIR=str(exports))
    cli("schedule", "tick")
    with sqlite3.connect(database) as db:
        now = int(time.time())
        previous = now - (now - 3 * 3600) % 86400
        db.execute("DELETE FROM bare_jobs WHERE kind='data_retention'")
        db.execute("UPDATE bare_schedules SET next_at=?,last_scheduled_at=NULL,missed_runs=0", (previous - 2 * 86400,))
    with ThreadPoolExecutor(max_workers=2) as pool:
        queued = sorted(pool.map(lambda _: int(cli("schedule", "tick").strip()), range(2)))
    assert queued == [0, 1]
    assert cli("schedule", "tick").strip() == "0"
    name, every, next_at, last, missed, skipped = cli("schedule", "status").strip().split("\t")
    assert name == "nightly-retention" and int(every) == 86400 and int(next_at) - int(last) == 86400
    assert int(missed) >= 2 and skipped == "0"
    with sqlite3.connect(database) as db:
        db.execute("UPDATE bare_schedules SET next_at=?", (previous,))
        db.execute("UPDATE bare_jobs SET state='running', attempts=1, lease_until=?", (now + 120,))
    with ThreadPoolExecutor(max_workers=2) as pool:
        assert list(pool.map(lambda _: cli("schedule", "tick").strip(), range(2))) == ["0", "0"]
    assert cli("schedule", "status").strip().split("\t")[-1] == "1"
    with sqlite3.connect(database) as db:
        db.execute("UPDATE bare_jobs SET lease_until=0")
    cli("worker", "--once")
    with sqlite3.connect(database) as db:
        assert db.execute("SELECT state,attempts FROM bare_jobs WHERE kind='data_retention'").fetchall() == [("done", 2)]
        db.execute("UPDATE bare_schedules SET next_at=?", (previous,))
    assert cli("schedule", "tick").strip() == "1"


if __name__ == "__main__":
    with TemporaryDirectory(prefix="bare-ops-") as temporary:
        exercise(Path(sys.argv[1]).resolve(), Path(temporary))
    print("Operations: diagnostics, redacted audit, concurrent schedule and worker pass")
