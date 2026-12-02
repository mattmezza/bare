#!/usr/bin/env python3
"""Exercise the starter's file routes over a real HTTP connection."""

from http.client import HTTPConnection
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from urllib.parse import urlsplit


def exercise(app, root):
    files = root / "files"
    files.mkdir(mode=0o700)
    env = {**os.environ, "BARE_DB": str(root / "app.db"), "BARE_FILE_DIR": str(files),
           "BARE_LISTEN": "127.0.0.1:0", "BARE_LOG_REQUESTS": "0"}

    def cli(*args):
        return subprocess.check_output([app, *args], env=env, text=True).strip()

    cli("migrate", "apply")
    for workspace in ("acme", "other"):
        cli("bootstrap", workspace, workspace, "https://example.test", workspace, f"{workspace}@example.test")
    token = cli("token", "acme", "1")
    outsider = cli("token", "other", "2")
    schema = json.loads(cli("openapi"))["paths"]
    docs = "/api/workspaces/{workspace_id}/files/{file_id}"
    assert "application/octet-stream" in schema[docs]["put"]["requestBody"]["content"]
    assert "application/octet-stream" in schema[docs + "/download"]["get"]["responses"]["206"]["content"]

    with subprocess.Popen([app, "serve"], env=env, stdout=subprocess.PIPE, text=True) as server:
        try:
            line = server.stdout.readline().strip()
            assert line.startswith("listening "), line
            base = urlsplit(line.removeprefix("listening "))

            def request(method, path, key=token, data=None, **headers):
                conn = HTTPConnection(base.hostname, base.port, timeout=10)
                try:
                    if key:
                        headers["Authorization"] = f"Bearer {key}"
                    if data is not None:
                        headers.update(Origin=base.geturl())
                        headers.setdefault("Content-Type", "application/octet-stream")
                    conn.request(method, path, body=data, headers=headers)
                    response = conn.getresponse()
                    return response.status, dict(response.getheaders()), response.read()
                finally:
                    conn.close()

            collection = "/api/workspaces/acme/files"
            item = collection + "/report"
            download = item + "/download"
            content = bytes(range(256)) * 600
            oversized = request("PUT", item, data=b"", **{"Content-Length": str(8 * 1024 * 1024 + 1)})
            assert oversized[0] == 413 and json.loads(oversized[2]) == {"error": {"status": 413}}
            assert request("PUT", item, data=content, **{"Content-Type": "multipart/form-data"})[0] == 422
            status, _, body = request("PUT", item, data=content)
            assert status == 200 and json.loads(body)["bytes"] == len(content), (status, body)
            assert request("PUT", item, data=content)[0] == 409
            assert len(list(files.iterdir())) == 1
            assert request("GET", collection, key=outsider)[0] == 404
            assert request("GET", item, key=outsider)[0] == 404
            assert request("GET", download, key=outsider)[0] == 404
            assert request("PUT", collection + "/other", key=outsider, data=content)[0] == 404
            assert request("DELETE", item, key=outsider, Origin=base.geturl())[0] == 404
            assert request("GET", download, key=None)[0] == 401
            assert json.loads(request("GET", collection + "?limit=1")[2])[0]["file_id"] == "report"
            assert json.loads(request("GET", collection + "?after=report")[2]) == []
            status, headers, body = request("GET", download)
            assert status == 200 and body == content
            assert headers["Cache-Control"] == "private, no-store"
            assert headers["Content-Type"] == "application/octet-stream"
            assert "attachment" in headers["Content-Disposition"]
            assert request("HEAD", download)[0] == 200
            assert request("GET", download, **{"If-None-Match": headers["ETag"]})[0] == 304
            status, headers, body = request("GET", download, Range="bytes=511-1022")
            assert status == 206 and body == content[511:1023]
            assert headers["Content-Range"] == f"bytes 511-1022/{len(content)}"
            assert request("GET", download, Range=f"bytes={len(content)}-")[0] == 416
            assert request("DELETE", item, Origin=base.geturl())[0] == 200
            assert request("GET", download)[0] == 404
            assert not list(files.iterdir())
            cli("quotas", "set", "acme", "unlimited", "1", str(len(content)))
            with ThreadPoolExecutor(max_workers=2) as pool:
                results = list(pool.map(lambda slug: request("PUT", collection + "/" + slug, data=content)[0],
                                        ["first", "second"]))
            assert sorted(results) == [200, 409], results
            assert len(list(files.iterdir())) == 1
            limits = json.loads(cli("quotas", "show", "acme"))
            assert limits["used_files"] == 1 and limits["used_file_bytes"] == len(content)
            assert json.loads(cli("quotas", "show", "other"))["files"] == -1
        finally:
            server.terminate()
            assert server.wait(timeout=10) == 0


if __name__ == "__main__":
    with TemporaryDirectory(prefix="bare-files-") as directory:
        exercise(Path(sys.argv[1]).resolve(), Path(directory))
    print("File REST: binary uploads, scope, bounded concurrent quota, private range downloads and deletion pass")
