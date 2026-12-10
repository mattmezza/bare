#!/usr/bin/env python3
"""Check direct HTTPS and optional OpenSSL-based driver traffic on loopback."""
from email import policy
from email.parser import BytesParser
import json
import hashlib
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import socketserver
import sqlite3
import ssl
import subprocess
import sys
import time
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.request import urlopen
from urllib.request import Request
from urllib.error import HTTPError, URLError


def certificates(folder):
    cert = str(folder / "cert.pem")
    key = str(folder / "key.pem")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                    "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
                    "-keyout", key, "-out", cert], check=True, stderr=subprocess.DEVNULL)
    return cert, key


def probe_server(app, environment, cert):
    subprocess.run([app, "migrate", "apply"], env=environment, check=True, stdout=subprocess.DEVNULL)
    with subprocess.Popen([app, "serve"], env=environment, stdout=subprocess.PIPE, text=True) as server:
        try:
            ready = server.stdout.readline()
            assert ready.startswith("listening https://"), ready
            url = ready.strip().split()[-1] + "/health/ready"
            with urlopen(url, context=ssl.create_default_context(cafile=cert), timeout=3) as response:
                assert json.load(response) == {"status": "ready"}
            try:
                urlopen(url, context=ssl.create_default_context(), timeout=3)
            except URLError as error:
                assert isinstance(error.reason, ssl.SSLCertVerificationError), error
            else:
                raise AssertionError("untrusted certificate accepted")
        finally:
            server.terminate()
            server.wait(timeout=10)


def fixture(server_type, handler, cert, key):
    server = server_type(("127.0.0.1", 0), handler)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    Thread(target=server.serve_forever, daemon=True).start()
    return server


class FixtureHTTPServer(ThreadingHTTPServer):
    def handle_error(self, request, address):
        if not isinstance(sys.exc_info()[1], (BrokenPipeError, ConnectionResetError)):
            super().handle_error(request, address)


class ObjectFixture(BaseHTTPRequestHandler):
    data = b""

    def log_message(self, *_):
        pass

    def authorized(self):
        authorization = self.headers.get("Authorization", "")
        return (self.path == "/bare-tests/driver-probe-ci" and
                authorization.startswith("AWS4-HMAC-SHA256 ") and "/eu-central-1/s3/" in authorization)

    def do_PUT(self):
        if not self.authorized():
            self.send_error(401)
            return
        length = int(self.headers["Content-Length"])
        assert length < 1024
        ObjectFixture.data = self.rfile.read(length)
        self.send_response(200)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_GET(self):
        if not self.authorized():
            self.send_error(401)
            return
        data, size = ObjectFixture.data, len(ObjectFixture.data)
        if requested := self.headers.get("Range"):
            first, last = (int(value) for value in requested.removeprefix("bytes=").split("-"))
            if first >= size:
                self.send_response(416)
                self.send_header("Content-Range", f"bytes */{size}")
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            last = min(last, size - 1)
            data = data[first:last + 1]
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {first}-{last}/{size}")
        else:
            self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


class MailFixture(socketserver.StreamRequestHandler):
    delivered = b""

    def reply(self, line):
        self.wfile.write(line + b"\r\n")

    def handle(self):
        self.reply(b"220 bare fixture")
        while command := self.rfile.readline(4096).strip():
            verb = command.split(maxsplit=1)[0].upper()
            if verb == b"DATA":
                self.reply(b"354 content follows")
                lines = []
                while (line := self.rfile.readline(4096)) and line.strip() != b".":
                    lines.append(line)
                MailFixture.delivered = b"".join(lines)
                self.reply(b"250 accepted")
            elif verb == b"QUIT":
                self.reply(b"221 bye")
                return
            else:
                self.reply(b"250 ok")


class ClientFixture(BaseHTTPRequestHandler):
    followed = False

    def log_message(self, *_):
        pass

    def do_PATCH(self):
        assert self.path == "/v1/data?q=a%2Bb"
        assert self.headers["X-Fixture"] == "yes"
        assert self.headers["Content-Type"] == "application/octet-stream"
        assert self.headers["Content-Length"] == "3"
        data = self.rfile.read(3)
        self.send_response(429)
        self.send_header("Retry-After", "2")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_HEAD(self):
        assert self.path == "/large"
        self.send_response(200)
        self.send_header("Content-Length", "32")
        self.end_headers()

    def do_GET(self):
        if self.path == "/slow":
            time.sleep(0.5)
        self.send_response(302 if self.path == "/redirect" else 200)
        if self.path == "/redirect":
            self.send_header("Location", "/followed")
        if self.path == "/followed":
            ClientFixture.followed = True
        if self.path == "/headers":
            for i in range(35):
                self.send_header(f"X-Fill-{i}", "a" * 1024)
        self.send_header("Content-Length", "32" if self.path == "/large" else "0")
        self.end_headers()
        if self.path == "/large":
            self.wfile.write(b"A" * 32)


def probe_http_client(probe, cert, key):
    server = fixture(FixtureHTTPServer, ClientFixture, cert, key)
    try:
        environment = dict(os.environ, BARE_TEST_CA=cert, BARE_TEST_HTTP=f"https://127.0.0.1:{server.server_port}")
        subprocess.run([probe, "http"], env=environment, check=True, timeout=8)
        assert not ClientFixture.followed
        environment.pop("BARE_TEST_CA")
        result = subprocess.run([probe, "http"], env=environment, timeout=8, capture_output=True)
        assert result.returncode != 0
    finally:
        server.shutdown()
        server.server_close()


class PublicFixture(BaseHTTPRequestHandler):
    peer = ""

    def log_message(self, *_):
        pass

    def do_POST(self):
        if self.path == "/slack":
            data = self.rfile.read(int(self.headers["Content-Length"]))
            timestamp = self.headers["X-Slack-Request-Timestamp"]
            expected = hmac.new(WebhookFixture.secret.encode(), f"v0:{timestamp}:".encode() + data,
                                hashlib.sha256).hexdigest()
            assert self.headers["X-Slack-Signature"] == "v0=" + expected and abs(time.time() - int(timestamp)) < 60
            assert self.headers["Content-Type"] == "application/json" and data == b'{"text":"probe"}'
            self.send_response(202)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        assert self.headers["X-Signature"] == "v0=fixture" and self.headers["User-Agent"] == "bare probe"
        assert self.headers["Content-Type"] == "application/json" and "Expect" not in self.headers
        data = self.rfile.read(int(self.headers["Content-Length"]))
        self.send_response(201 if self.path == "/hook" else 302)
        self.send_header("Location", "/page")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        locations = {"/redirect": "/page", "/loop": "/loop", "/to-ftp": "ftp://127.0.0.1/page",
                     "/to-http": f"http://127.0.0.1:{self.server.server_port}/page",
                     "/to-credentials": f"http://user:secret@127.0.0.1:{self.server.server_port}/page",
                     "/to-loopback": f"http://localhost:{self.server.server_port}/page"}
        assert "Authorization" not in self.headers
        if self.path == "/slow":
            time.sleep(0.5)
        body = b"A" * 100 if self.path == "/large" else b"page" if self.path == "/page" else b""
        self.send_response(302 if self.path in locations else 200)
        if self.path in locations:
            self.send_header("Location", locations[self.path])
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def probe_public_fetch(probe, cert, key):
    secure = fixture(FixtureHTTPServer, PublicFixture, cert, key)
    plain = FixtureHTTPServer(("127.0.0.1", 0), PublicFixture)
    Thread(target=plain.serve_forever, daemon=True).start()
    try:
        environment = dict(os.environ, BARE_TEST_CA=cert,
                           BARE_TEST_PUBLIC_HTTP=f"http://127.0.0.1:{plain.server_port}",
                           BARE_TEST_PUBLIC_HTTPS=f"https://127.0.0.1:{secure.server_port}")
        subprocess.run([probe, "public"], env=environment, check=True, timeout=20)
        subprocess.run([probe, "webhook"], env=environment, check=True, timeout=20)
    finally:
        for server in (secure, plain):
            server.shutdown()
            server.server_close()


class WebhookFixture(BaseHTTPRequestHandler):
    deliveries = []
    secret = "local-webhook-fixture-only-0123456789"

    def log_message(self, *_):
        pass

    def do_POST(self):
        event = self.headers["Bare-Topic"]
        delivery_id = self.headers["Bare-Delivery-Id"]
        timestamp = self.headers["Bare-Timestamp"]
        body = self.rfile.read(int(self.headers["Content-Length"]))
        signed = f"{timestamp}.{delivery_id}.{event}.".encode() + body
        signature = hmac.new(self.secret.encode(), signed, hashlib.sha256).hexdigest()
        assert self.headers["Bare-Signature"] == "v1=" + signature
        self.deliveries.append((delivery_id, event, json.loads(body)))
        self.send_response(503 if len(self.deliveries) == 1 else 204)
        self.send_header("Content-Length", "0")
        self.end_headers()


def probe_outbox(app, folder, cert, key):
    receiver = fixture(FixtureHTTPServer, WebhookFixture, cert, key)
    database = folder / "outbox.db"
    (folder / "mail").mkdir()
    env = dict(os.environ, BARE_DB=str(database), BARE_MAIL_DIR=str(folder / "mail"),
               BARE_LISTEN="127.0.0.1:0", BARE_LOG_REQUESTS="0", BARE_WEBHOOK_CA=cert,
               BARE_WEBHOOK_URL=f"https://127.0.0.1:{receiver.server_port}/inbound",
               BARE_WEBHOOK_SECRET=WebhookFixture.secret)

    def cli(*arguments):
        return subprocess.check_output([app, *arguments], env=env, text=True, timeout=15).strip()

    try:
        cli("migrate", "apply")
        cli("bootstrap", "acme", "Acme", "https://issuer.example.test", "owner", "owner@example.test")
        token = cli("token", "acme", "1")
        with subprocess.Popen([app, "serve"], env=env, stdout=subprocess.PIPE, text=True) as server:
            try:
                url = server.stdout.readline().strip().split()[-1]

                def issue_request(slug, private=False):
                    return Request(url + "/api/workspaces/acme/issues", method="POST",
                        headers={"Origin": url, "Authorization": "Bearer " + token,
                                 "Content-Type": "application/json"},
                        data=json.dumps({"issue_id": slug, "title": slug, "private": private}).encode())

                with sqlite3.connect(database) as db:
                    db.execute("CREATE TRIGGER reject_webhook BEFORE INSERT ON bare_jobs "
                               "WHEN new.kind='bare_webhook' BEGIN SELECT RAISE(ABORT,'fixture'); END")
                try:
                    urlopen(issue_request("rejected"), timeout=5).close()
                except HTTPError as error:
                    assert error.code == 409
                else:
                    raise AssertionError("event persistence failure should roll back the request")
                with sqlite3.connect(database) as db:
                    assert db.execute("SELECT count(*) FROM issues").fetchone() == (0,)
                    assert db.execute("SELECT count(*) FROM bare_jobs").fetchone() == (0,)
                    db.execute("DROP TRIGGER reject_webhook")
                for slug, private in (("visible", False), ("confidential", True)):
                    with urlopen(issue_request(slug, private), timeout=5) as response:
                        assert response.status == 200
            finally:
                server.terminate()
                assert server.wait(timeout=10) == 0
        with sqlite3.connect(database) as db:
            assert db.execute("SELECT count(*) FROM bare_jobs WHERE kind='bare_webhook'").fetchone() == (1,)
        for _ in range(3):
            cli("worker", "--once")
        with sqlite3.connect(database) as db:
            assert db.execute("SELECT state,attempts FROM bare_jobs WHERE kind='bare_webhook'").fetchone() == (
                "pending", 1)
            db.execute("UPDATE bare_jobs SET available_at=0 WHERE kind='bare_webhook'")
        cli("worker", "--once")
        with sqlite3.connect(database) as db:
            assert db.execute("SELECT state,attempts FROM bare_jobs WHERE kind='bare_webhook'").fetchone() == ("done", 2)
        first, retry = WebhookFixture.deliveries
        assert first == retry and first[1:] == ("issue.created", {"workspace_id": "acme", "issue_id": "visible"})
    finally:
        receiver.shutdown()
        receiver.server_close()


def probe_drivers(probe, cert, key):
    web = fixture(FixtureHTTPServer, ObjectFixture, cert, key)
    mail = fixture(socketserver.ThreadingTCPServer, MailFixture, cert, key)
    try:
        environment = dict(os.environ, BARE_TEST_CA=cert, BARE_TEST_USER="fixture",
                           BARE_TEST_PASSWORD="fixture-only", BARE_TEST_S3_REGION="eu-central-1",
                           BARE_TEST_S3_KEY="driver-probe-ci",
                           BARE_TEST_S3=f"https://127.0.0.1:{web.server_port}/bare-tests")
        subprocess.run([probe, "s3"], env=environment, check=True, timeout=8)
        assert ObjectFixture.data == b"bare fixture bytes\n"
        environment.pop("BARE_TEST_CA")
        result = subprocess.run([probe, "s3"], env=environment, timeout=8, capture_output=True)
        assert result.returncode != 0
        environment.pop("BARE_TEST_USER")
        environment.pop("BARE_TEST_PASSWORD")
        environment.update(BARE_TEST_SMTP=f"smtps://127.0.0.1:{mail.server_address[1]}",
                           BARE_TEST_FROM="from@example.test", BARE_TEST_TO="to@example.test", BARE_TEST_CA=cert)
        subprocess.run([probe, "smtp"], env=environment, check=True, timeout=8)
        message = BytesParser(policy=policy.strict).parsebytes(MailFixture.delivered)
        assert message["Subject"] == "bare driver fixture"
        assert message.get_content_type() == "text/plain" and "mail fixture content" in message.get_content()
        subprocess.run([probe, "smtp-inline"], env=environment, check=True, timeout=8)
        assert len(MailFixture.delivered) < 1500 * 1024
        assert all(len(line) <= 100 for line in MailFixture.delivered.splitlines())
        message = BytesParser(policy=policy.strict).parsebytes(MailFixture.delivered)
        assert message.get_content_type() == "multipart/alternative"
        plain, related = list(message.iter_parts())
        assert plain.get_content_type() == "text/plain" and "mail fixture content" in plain.get_content()
        assert related.get_content_type() == "multipart/related"
        assert related.get_param("type") == "text/html"
        html, logo, banner = list(related.iter_parts())
        assert html.get_content_type() == "text/html"
        assert 'src="cid:logo@example.test"' in html.get_content()
        assert 'src="cid:banner@example.test"' in html.get_content()
        for part, name, mime, length in ((logo, "logo", "image/png", 1024 * 1024),
                                         (banner, "banner", "image/jpeg", 8 * 1024)):
            assert part.get_content_type() == mime
            assert part["Content-ID"] == f"<{name}@example.test>"
            assert part.get_content_disposition() == "inline"
            assert part.get_payload(decode=True) == bytes(range(256)) * (length // 256)
    finally:
        for server in (web, mail):
            server.shutdown()
            server.server_close()


def main():
    app = str(Path(sys.argv[1]).resolve())
    with TemporaryDirectory(prefix="bare-tls-") as directory:
        folder = Path(directory)
        cert, key = certificates(folder)
        environment = dict(os.environ, BARE_DB=str(folder / "test.db"), BARE_TLS_CERT=cert,
                           BARE_TLS_KEY=key, BARE_LISTEN="127.0.0.1:0", BARE_LOG_REQUESTS="0")
        probe_server(app, environment, cert)
        print("Direct HTTPS with explicitly trusted certificate, untrusted certificate rejected")
        if len(sys.argv) > 2:
            probe = str(Path(sys.argv[2]).resolve())
            probe_drivers(probe, cert, key)
            probe_http_client(probe, cert, key)
            probe_public_fetch(probe, cert, key)
            probe_outbox(app, folder, cert, key)
            print("HTTPS client, public fetch, subscription webhook transport, ranged S3 and SMTP TLS fixtures, signed webhook retry, unknown CA rejected")


if __name__ == "__main__":
    main()
