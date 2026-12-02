#!/usr/bin/env python3
"""Check direct HTTPS and optional OpenSSL-based driver traffic on loopback."""
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import socketserver
import ssl
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.request import urlopen
from urllib.error import URLError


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
        self.send_response(200)
        self.send_header("Content-Length", str(len(ObjectFixture.data)))
        self.end_headers()
        self.wfile.write(ObjectFixture.data)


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
        assert b"Subject: bare driver fixture" in MailFixture.delivered
        assert b"mail fixture content" in MailFixture.delivered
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
            probe_drivers(str(Path(sys.argv[2]).resolve()), cert, key)
            print("S3-style PUT/GET and SMTP TLS fixtures, HTTP client rejects unknown CA")


if __name__ == "__main__":
    main()
