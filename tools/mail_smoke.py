#!/usr/bin/env python3
"""Read starter previews and worker captures with an independent MIME parser."""

from email import policy
from email.parser import BytesParser
from email.utils import parsedate_to_datetime
import json
import os
from pathlib import Path
import re
import secrets
import sqlite3
import stat
import subprocess
import sys
from tempfile import TemporaryDirectory


def message_parts(raw):
    assert b"\n" not in raw.replace(b"\r\n", b"")
    message = BytesParser(policy=policy.strict).parsebytes(raw)
    assert parsedate_to_datetime(message["Date"]) is not None
    assert message.get_content_type() == "multipart/alternative"
    text, html = message.iter_parts()
    assert text.get_content_type() == "text/plain" and html.get_content_type() == "text/html"
    return message, text.get_content().replace("\r\n", "\n"), html.get_content().replace("\r\n", "\n")


def exercise(app, folder):
    inbox = folder / "inbox"
    inbox.mkdir(mode=0o700)
    database = folder / "app.db"
    env = dict(os.environ, BARE_DB=str(database), BARE_MAIL_DIR=str(inbox), BARE_MAIL_DRIVER="capture",
               BARE_MAIL_FROM="sender@example.test", BARE_ORIGIN="https://example.test", BARE_LOCALE="de",
               BARE_INVITE_MAIL_KEY=secrets.token_hex(32))
    invalid_config = dict(env, BARE_MAIL_DRIVER="invalid")

    def cli(*args, config=env, expected=0):
        result = subprocess.run([app, *args], cwd=folder, env=config, capture_output=True, timeout=15)
        assert result.returncode == expected, (args, result.stderr)
        return result.stdout

    previews = {
        ("invitation", "en"): "Your bare workspace invitation",
        ("invitation", "de"): "Einladung zum bare-Arbeitsbereich",
        ("issue_changed", "en"): "Issue changed",
        ("issue_changed", "de"): "Vorgang geändert",
    }
    for (name, locale), subject in previews.items():
        arguments = ("mail", "preview", name, locale)
        message, text, html = message_parts(cli(*arguments, "eml", config=invalid_config))
        assert message["Subject"] == subject
        assert text == cli(*arguments, "text", config=invalid_config).decode()
        assert html == cli(*arguments, "html", config=invalid_config).decode()
        assert "sample-workspace" in text and f'lang="{locale}"' in html
        if name == "invitation":
            assert 'href="https://example.test/sign-in"' in html
            assert "PREVIEW-NOT-A-LIVE-CODE" in text and "PREVIEW-NOT-A-LIVE-CODE" in html
    assert not cli("mail", "preview", "invitation", "../en", "eml", expected=1)
    assert not cli("mail", "preview", "invitation", "en", "unknown", expected=1)
    assert not cli("check", config=invalid_config)
    assert not database.exists() and not list(inbox.iterdir())

    cli("migrate", "apply")
    cli("bootstrap", "acme", "Acme", "https://issuer.example.test", "owner", "owner@example.test")
    code = cli("invite", "acme", "invitee@example.test", "member").decode().strip()
    with sqlite3.connect(database) as db:
        job, locale, payload = db.execute("SELECT id,locale,payload FROM bare_jobs").fetchone()
        assert locale == "de" and code not in payload and payload.startswith("legacy.")
        # An older release recorded only nonce and digest.
        db.execute("UPDATE bare_jobs SET payload=substr(payload,8) WHERE id=?", (job,))
    rotated = dict(env, BARE_INVITE_MAIL_KEY_VERSION="next", BARE_INVITE_MAIL_KEY=secrets.token_hex(32),
                   BARE_INVITE_MAIL_PREVIOUS_VERSION="legacy", BARE_INVITE_MAIL_PREVIOUS_KEY=env["BARE_INVITE_MAIL_KEY"])
    inventory = [json.loads(row) for row in cli("secrets", "status", config=rotated).splitlines()]
    assert inventory == [{"version": "legacy", "active": False, "available": True, "jobs": 1},
                         {"version": "next", "active": True, "available": True, "jobs": 0}]
    retired = {name: value for name, value in rotated.items() if "PREVIOUS" not in name}
    assert b'"available":false,"jobs":1' in cli("secrets", "status", config=retired, expected=1)
    cli("worker", "--once", config=dict(rotated, BARE_LOCALE="en"))
    capture = inbox / f"job-{job}.eml"
    original = capture.read_bytes()
    message, text, html = message_parts(original)
    assert stat.S_IMODE(capture.stat().st_mode) == 0o600
    assert message["From"] == "sender@example.test" and message["To"] == "invitee@example.test"
    assert message["Subject"] == previews["invitation", "de"]
    assert re.search(r"Code: ([0-9a-f]{64})", text)[1] == code
    assert 'href="https://example.test/sign-in"' in html and code in html
    assert "PREVIEW-NOT-A-LIVE-CODE" not in text and "PREVIEW-NOT-A-LIVE-CODE" not in html

    with sqlite3.connect(database) as db:
        assert db.execute("SELECT state FROM bare_jobs WHERE id=?", (job,)).fetchone() == ("done",)
        # Simulate losing the acknowledgement after publishing the first capture.
        db.execute("UPDATE bare_jobs SET state='running',lease_until=0 WHERE id=?", (job,))
    cli("worker", "--once", config=dict(env, BARE_ORIGIN="https://new.example.test"))
    assert list(inbox.iterdir()) == [capture] and capture.read_bytes() == original

    cli("invite", "acme", "expired@example.test", "member")
    with sqlite3.connect(database) as db:
        db.execute("UPDATE invitations SET expires_at=0 WHERE email='expired@example.test'")
    cli("worker", "--once")
    assert list(inbox.iterdir()) == [capture]
    with sqlite3.connect(database) as db:
        assert db.execute("SELECT state,attempts FROM bare_jobs ORDER BY id").fetchall() == [("done", 2), ("done", 1)]
    assert b'"version":"legacy"' not in cli("secrets", "status", config=retired)
    next_code = cli("invite", "acme", "rotation@example.test", "member", config=retired).decode().strip()
    with sqlite3.connect(database) as db:
        new_id, payload = db.execute("SELECT id,payload FROM bare_jobs ORDER BY id DESC LIMIT 1").fetchone()
        assert payload.startswith("next.")
    cli("worker", "--once", config=retired)
    _, text, html = message_parts((inbox / f"job-{new_id}.eml").read_bytes())
    assert next_code in text and next_code in html
    print("Mail: localized previews, multipart capture, retry, expiry, and overlapping secret versions passed")


if __name__ == "__main__":
    with TemporaryDirectory(prefix="bare-mail-") as directory:
        exercise(Path(sys.argv[1]).resolve(), Path(directory))
