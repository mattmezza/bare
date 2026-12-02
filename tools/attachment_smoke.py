#!/usr/bin/env python3
"""Exercise the quarantine state machine and worker-generated thumbnail over HTTP."""
from base64 import b64decode
import http.client
import json
import os
from pathlib import Path
import select
import sqlite3
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import zlib

SIGNATURE = b"\x89PNG\r\n\x1a\n"
JPEG = b64decode("/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjL/wAARCAAMABQDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAb/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFQEBAQAAAAAAAAAAAAAAAAAAAAX/xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oADAMBAAIRAxEAPwCVAWEcAB//2Q==")


def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


def png(width, height, pixels):
    header = chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    data = chunk(b"IDAT", zlib.compress(pixels))
    return SIGNATURE + header + chunk(b"tEXt", b"Description\0original-metadata") + data + chunk(b"IEND", b"")


def exercise(app, folder):
    files = folder / "blobs"
    files.mkdir(mode=0o700)
    database = folder / "app.db"
    env = dict(os.environ, BARE_DB=str(database), BARE_LISTEN="127.0.0.1:0",
               BARE_FILE_DIR=str(files), BARE_LOG_REQUESTS="0",
               BARE_ATTACHMENT_REVIEW="1", BARE_ATTACHMENT_THUMBNAILS="1")

    def cli(*args, expected=0):
        result = subprocess.run([app, *args], cwd=folder, capture_output=True, env=env, timeout=15)
        assert result.returncode == expected, (args, result.returncode, result.stderr)
        return result.stdout

    versions = json.loads(cli("version", "--json"))
    assert versions["libpng"] and versions["libjpeg"]
    cli("migrate", "apply")
    cli("bootstrap", "acme", "Acme", "https://fixture.invalid", "owner", "owner@example.test")
    cli("bootstrap", "other", "Other", "https://fixture.invalid", "other", "other@example.test")
    token = cli("token", "acme", "1").decode().strip()
    outsider = cli("token", "other", "2").decode().strip()

    with subprocess.Popen([app, "serve"], cwd=folder, env=env, text=True, stdout=subprocess.PIPE) as server:
        try:
            assert select.select([server.stdout], [], [], 10)[0]
            origin = server.stdout.readline().strip().removeprefix("listening ")
            address = origin.removeprefix("http://")
            assert address.startswith("127.0.0.1:")

            def request(method, file, body=None, credential=token, headers=None):
                connection = http.client.HTTPConnection(address, timeout=6)
                try:
                    request_headers = {"Origin": origin, **(headers or {})}
                    if credential:
                        request_headers["Authorization"] = "Bearer " + credential
                    if body is not None:
                        request_headers["Content-Type"] = "application/octet-stream"
                    connection.request(method, "/api/workspaces/acme/files/" + file, body, request_headers)
                    response = connection.getresponse()
                    return response.status, {key.lower(): value for key, value in response.getheaders()}, response.read()
                finally:
                    connection.close()

            def waiting_id(name, data):
                status, _, body = request("PUT", name, data)
                assert status == 200 and json.loads(body)["review"] == "pending", (status, body)
                assert request("GET", name + "/download")[0] == request("GET", name + "/preview")[0] == 404
                pending = [row.split() for row in cli("attachments", "list", "acme").decode().splitlines()]
                review_id = next(parts[1] for parts in pending if parts[0] == name)
                assert cli("attachments", "inspect", "acme", name, review_id) == data
                return review_id

            original = png(300, 150, (b"\0" + b"\x40\x70\x94" * 300) * 150)
            review_id = waiting_id("picture", original)
            cli("attachments", "approve", "acme", "picture", "0" * 64, expected=1)
            cli("attachments", "approve", "acme", "picture", review_id)
            assert request("GET", "picture/download")[2] == original
            assert request("GET", "picture/preview")[0] == 404
            cli("worker", "--once")
            status, headers, preview = request("GET", "picture/preview")
            assert status == 200 and headers["content-type"] == "image/png"
            assert "private" in headers["cache-control"]
            assert preview.startswith(SIGNATURE) and b"original-metadata" not in preview
            assert struct.unpack(">II", preview[16:24]) == (192, 96)
            assert request("GET", "picture/preview", headers={"Range": "bytes=0-7"})[2] == SIGNATURE
            assert request("GET", "picture/preview", headers={"If-None-Match": headers["etag"]})[0] == 304
            assert request("GET", "picture/preview", credential=outsider)[0] == 404
            assert request("GET", "picture/preview", credential=None)[0] == 401
            assert json.loads(request("GET", "picture")[2])["preview"] == "ready"

            # A duplicate delivery leaves the published derivative and audit trail intact.
            with sqlite3.connect(database) as db:
                db.execute("UPDATE bare_jobs SET state='running',lease_until=0 WHERE kind='attachment_thumbnail'")
            cli("worker", "--once")
            assert request("GET", "picture/preview")[2] == preview
            assert b"attachment.approved" in cli("audit", "acme", "attachment.approved")
            assert request("DELETE", "picture")[0] == 200
            with sqlite3.connect(database) as db:
                assert db.execute("SELECT count(*) FROM workspace_file_previews").fetchone() == (0,)
            second_id = waiting_id("picture", JPEG)
            assert second_id != review_id
            cli("attachments", "approve", "acme", "picture", review_id, expected=1)
            cli("attachments", "approve", "acme", "picture", second_id)
            cli("worker", "--once")
            status, _, normalized = request("GET", "picture/preview")
            assert status == 200 and struct.unpack(">II", normalized[16:24]) == (20, 12)

            review_id = waiting_id("unreviewed", b"sample attachment")
            cli("attachments", "reject", "acme", "unreviewed", review_id)
            assert request("GET", "unreviewed/download")[0] == 404
            assert json.loads(request("GET", "unreviewed")[2])["review"] == "rejected"
            assert b"attachment.rejected" in cli("audit", "acme", "attachment.rejected")
            for key, payload in (("text", b"ordinary file"), ("broken", original[:-12]),
                                 ("oversized", png(5000, 5000, b""))):
                review_id = waiting_id(key, payload)
                cli("attachments", "approve", "acme", key, review_id)
                cli("worker", "--once")
                assert json.loads(request("GET", key)[2])["preview"] == "unsupported"
                assert request("GET", key + "/preview")[0] == 404
        finally:
            server.terminate()
            assert server.wait(timeout=10) == 0
    print("Attachments: quarantine, scoped delivery, review fencing, PNG and JPEG, limits and duplicate jobs passed")


if __name__ == "__main__":
    with TemporaryDirectory(prefix="bare-attachment-") as temporary:
        exercise(Path(sys.argv[1]).resolve(), Path(temporary))
