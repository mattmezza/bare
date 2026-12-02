#!/usr/bin/env python3
"""Verify workspace archive authorization, replay and bounded retention through the CLI."""

import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory


def exercise(app, folder):
    archives = folder / "exports"
    archives.mkdir(mode=0o700)
    database = folder / "app.db"
    env = dict(os.environ, BARE_DB=str(database), BARE_EXPORT_DIR=str(archives))

    def cli(*args, expected=0):
        result = subprocess.run([app, *args], env=env, text=True, capture_output=True, timeout=15)
        assert result.returncode == expected, (args, result.stderr)
        return result.stdout.strip()

    cli("migrate", "apply")
    cli("bootstrap", "acme", "Acme", "https://issuer.example.test", "owner", "owner@example.test")
    cli("bootstrap", "other", "Other", "https://issuer.example.test", "outsider", "outsider@example.test")
    with sqlite3.connect(database) as db:
        db.execute("INSERT INTO issues(workspace,slug,title,author_id,private,status) VALUES"
                   " ('acme','private',?,1,1,'draft'), ('other','foreign',?,2,0,'draft')",
                   ("Private 'quoted' ☁", "Cross-workspace issue"))
        db.execute("INSERT INTO workspace_files(workspace,slug,storage_key,author_id,bytes)"
                   " VALUES ('acme','attachment','mock',1,150)")
        db.execute("INSERT INTO memberships VALUES ('acme',2,'member')")
    assert not cli("export", "request", "acme", "2", expected=1)
    archive = cli("export", "request", "acme", "1")
    assert len(archive) == 64
    assert cli("export", "status", archive, "1") == "pending"
    assert not cli("export", "read", archive, "1", expected=1)
    with sqlite3.connect(database) as db:
        db.execute("UPDATE bare_jobs SET state='failed' WHERE payload=?", (archive,))
    assert cli("export", "status", archive, "1") == "failed"
    with sqlite3.connect(database) as db:
        db.execute("UPDATE bare_jobs SET state='pending' WHERE payload=?", (archive,))
    cli("worker", "--once")
    assert cli("export", "status", archive, "1") == "ready"
    content = cli("export", "read", archive, "1")
    assert [json.loads(line) for line in content.splitlines()] == [
        {"type": "issue", "issue_id": "private", "title": "Private 'quoted' ☁", "private": True,
         "status": "draft", "priority": 0},
        {"type": "file", "file_id": "attachment", "bytes": 150},
    ]
    assert not cli("export", "read", archive, "2", expected=1)
    with sqlite3.connect(database) as db:
        # Simulate the worker dying after durable publication but before acknowledgment.
        db.execute("UPDATE workspace_exports SET ready=0 WHERE id=?", (archive,))
        db.execute("UPDATE bare_jobs SET state='running',lease_until=0")
        db.execute("UPDATE issues SET title='Changed after the snapshot' WHERE workspace='acme'")
    cli("worker", "--once")
    assert cli("export", "read", archive, "1") == content
    with sqlite3.connect(database) as db:
        db.execute("UPDATE memberships SET role='admin' WHERE workspace='acme' AND user_id=1")
        db.execute("UPDATE memberships SET role='owner' WHERE workspace='acme' AND user_id=2")
    assert not cli("export", "read", archive, "1", expected=1)
    assert not cli("export", "read", archive, "2", expected=1)

    with sqlite3.connect(database) as db:
        db.execute("UPDATE workspace_exports SET expires_at=1")
        db.executemany("INSERT INTO sessions VALUES (?,1,'unused',1)", [(f"expired-{i}",) for i in range(130)])
        db.execute("INSERT INTO sessions VALUES ('active',1,'unused',unixepoch()+3600)")
        db.execute("INSERT INTO invitations VALUES ('expired','acme','unused@example.test','member',1)")
        db.execute("INSERT INTO api_tokens(digest,user_id,workspace,expires_at) VALUES ('expired',1,'acme',1)")
    staging = archives / f"{archive}.1.tmp"
    staging.write_text("partial archive after crash")
    cli("retention", "enqueue")
    cli("worker", "--once")
    with sqlite3.connect(database) as db:
        assert db.execute("SELECT count(*) FROM sessions WHERE expires_at<=1").fetchone() == (2,)
    cli("worker", "--once")
    assert not list(archives.iterdir())
    with sqlite3.connect(database) as db:
        assert db.execute("SELECT digest FROM sessions").fetchall() == [("active",)]
        for table in ("invitations", "api_tokens", "workspace_exports"):
            assert db.execute(f"SELECT count(*) FROM {table}").fetchone() == (0,)
        assert db.execute("SELECT count(*) FROM issues").fetchone() == (2,)
    print("Data jobs: scoped archive, stable replay, ownership change and batched expiry pass")


if __name__ == "__main__":
    with TemporaryDirectory(prefix="bare-data-") as directory:
        exercise(Path(sys.argv[1]).resolve(), Path(directory))
