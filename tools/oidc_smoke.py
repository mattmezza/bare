#!/usr/bin/env python3
"""Exercise OAuth2 Proxy, Caddy and bare against a signed loopback OIDC fixture."""
import base64
from contextlib import ExitStack
import hashlib
from http.cookiejar import CookieJar
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import secrets
import socket
import ssl
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread
import time
from urllib.error import HTTPError, URLError
from urllib.parse import parse_qs, urlencode, urlsplit
from urllib.request import build_opener, HTTPCookieProcessor, HTTPSHandler, Request

from tls_smoke import certificates

ROOT = Path(__file__).resolve().parents[1]


def port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def b64(raw):
    return base64.urlsafe_b64encode(raw).decode().rstrip("=")


class IdentityServer(ThreadingHTTPServer):
    mode = "valid"
    callback = None

    def __init__(self, cert, key):
        super().__init__(("127.0.0.1", 0), Identity)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        self.socket = context.wrap_socket(self.socket, server_side=True)
        self.issuer = f"https://127.0.0.1:{self.server_port}"
        self.key = key
        self.codes = {}
        text = subprocess.check_output(["openssl", "rsa", "-in", key, "-pubout", "-text", "-noout"],
                                       text=True, stderr=subprocess.DEVNULL)
        modulus = "".join(re.search(r"modulus:(.*?)publicExponent", text, re.S | re.I)[1].split()).replace(":", "")
        self.jwk = {"kty": "RSA", "use": "sig", "alg": "RS256", "kid": "fixture",
                    "n": b64(int(modulus, 16).to_bytes(256, "big")), "e": "AQAB"}

    def token(self, claims, bad_signature=False):
        metadata = b64(json.dumps({"kid": "fixture", "alg": "RS256"}).encode())
        compact = (metadata + "." + b64(json.dumps(claims).encode())).encode()
        signature = subprocess.check_output(["openssl", "dgst", "-sha256", "-sign", self.key], input=compact)
        if bad_signature:
            signature = bytes([signature[0] ^ 1]) + signature[1:]
        return compact.decode() + "." + b64(signature)


class Identity(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def respond(self, status, value):
        body = json.dumps(value).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        uri = urlsplit(self.path)
        if uri.path == "/.well-known/openid-configuration":
            issuer = self.server.issuer
            return self.respond(200, {"issuer": issuer, "authorization_endpoint": issuer + "/authorize",
                "token_endpoint": issuer + "/token", "jwks_uri": issuer + "/keys", "response_types_supported": ["code"],
                "token_endpoint_auth_methods_supported": ["client_secret_basic", "client_secret_post"],
                "subject_types_supported": ["public"], "id_token_signing_alg_values_supported": ["RS256"],
                "code_challenge_methods_supported": ["S256"]})
        if uri.path == "/keys":
            return self.respond(200, {"keys": [self.server.jwk]})
        if uri.path != "/authorize":
            return self.respond(404, {})
        query = {key: values[0] for key, values in parse_qs(uri.query).items()}
        assert query["code_challenge_method"] == "S256" and query["nonce"]
        if "/oauth2-link/" in query["redirect_uri"]:
            assert query["prompt"] == "login"
        code = secrets.token_urlsafe(15)
        self.server.codes[code] = query
        state = "altered" if self.server.mode == "state" else query["state"]
        self.server.callback = query["redirect_uri"] + "?" + urlencode({"state": state, "code": code})
        self.send_response(302)
        self.send_header("Location", self.server.callback)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_POST(self):
        if self.path != "/token":
            return self.respond(404, {})
        body = parse_qs(self.rfile.read(int(self.headers["Content-Length"])).decode())
        query = self.server.codes.pop(body.get("code", [""])[0], None)
        verifier = body.get("code_verifier", [""])[0]
        if not query or not verifier or b64(hashlib.sha256(verifier.encode()).digest()) != query["code_challenge"]:
            return self.respond(400, {"error": "invalid_grant"})
        mode = self.server.mode
        now = int(time.time())
        linking = "/oauth2-link/" in query["redirect_uri"]
        claims = {"iss": "https://wrong.invalid" if mode == "issuer" else self.server.issuer,
            "aud": "wrong-client" if mode == "audience" else "bare-fixture",
            "sub": "other-subject" if linking else "fixture-subject",
            "email": "additional@example.test" if linking else "invitee@example.test",
            "email_verified": mode != "email", "iat": now - 120,
            "auth_time": now - 121 if mode == "stale-auth" else now,
            "exp": now - 1 if mode == "expired" else now + 120, "nonce": "wrong" if mode == "nonce" else query["nonce"]}
        return self.respond(200, {"access_token": "local-opaque", "token_type": "Bearer", "expires_in": 120,
            "id_token": self.server.token(claims, mode == "signature")})


def launch(stack, folder, name, command, environment=None):
    log = stack.enter_context((folder / f"{name}.log").open("w+"))
    process = subprocess.Popen(command, stdout=log, stderr=log, env=environment)

    def stop():
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()

    stack.callback(stop)
    return process, log


def wait_for(url, process, log, context=None):
    deadline = time.monotonic() + 12
    opener = build_opener(HTTPSHandler(context=context))
    while process.poll() is None and time.monotonic() < deadline:
        try:
            with opener.open(url, timeout=0.3):
                return
        except (OSError, URLError):
            time.sleep(0.1)
    log.seek(0)
    raise AssertionError(log.read())


def code(browser, url):
    try:
        with browser.open(url, timeout=7) as response:
            return response.status
    except HTTPError as error:
        return error.code


def main():
    if len(sys.argv) != 4:
        raise SystemExit("usage: oidc_smoke.py APP OAUTH2_PROXY CADDY")
    app, broker, caddy = [str(Path(path).resolve()) for path in sys.argv[1:]]
    with TemporaryDirectory(prefix="bare-oidc-") as temporary, ExitStack() as stack:
        folder = Path(temporary)
        cert, key = certificates(folder)
        context = ssl.create_default_context(cafile=cert)
        provider = stack.enter_context(IdentityServer(cert, key))
        Thread(target=provider.serve_forever, daemon=True).start()
        stack.callback(provider.shutdown)
        bare_port, broker_port, edge_port, link_port = port(), port(), port(), port()
        base = f"https://127.0.0.1:{edge_port}"
        secret = secrets.token_hex(32)
        env = dict(os.environ, BARE_DB=str(folder / "app.db"), BARE_HOST=f"127.0.0.1:{edge_port}",
                   BARE_LISTEN=f"127.0.0.1:{bare_port}", BARE_ORIGIN=base,
                   BARE_BROKER_KEY=secret, BARE_OIDC_ISSUER=provider.issuer, BARE_LOG_REQUESTS="0",
                   BARE_ACCOUNT_LINK="1")

        def app_run(*args):
            return subprocess.check_output([app, *args], env=env, text=True).strip()

        app_run("migrate", "apply")
        app_run("bootstrap", "acme", "Acme", provider.issuer, "owner", "owner@example.test")
        invite = app_run("invite", "acme", "invitee@example.test", "member")
        launch(stack, folder, "app", [app, "serve"], env)
        def start_broker(name, http_port, prefix, options=()):
            process, log = launch(stack, folder, name, [broker, "--provider=oidc",
                f"--oidc-issuer-url={provider.issuer}", "--client-id=bare-fixture", "--client-secret=fixture-only",
                f"--proxy-prefix={prefix}", f"--redirect-url={base}{prefix}/callback",
                f"--http-address=127.0.0.1:{http_port}", f"--cookie-name=_{name}",
                "--cookie-secret=" + base64.urlsafe_b64encode(secrets.token_bytes(32)).decode(),
                "--cookie-secure", "--email-domain=*", "--upstream=static://202", "--set-xauthrequest",
                "--reverse-proxy", "--skip-provider-button", "--insecure-oidc-skip-nonce=false",
                "--code-challenge-method=S256", f"--provider-ca-file={cert}", *options])
            wait_for(f"http://127.0.0.1:{http_port}/ping", process, log)

        start_broker("broker", broker_port, "/oauth2")
        start_broker("link", link_port, "/oauth2-link", ("--prompt=login", "--set-authorization-header"))
        caddy_config = folder / "Caddyfile"
        config = (ROOT / "config/Caddyfile").read_text().replace(
            "{$BARE_EDGE_HOST:issues.example.com} {", f"{base} {{\n    tls {cert} {key}")
        caddy_config.write_text("{\n    admin off\n    auto_https disable_redirects\n}\n" + config)
        edge = dict(env, BARE_WEB_UPSTREAM=f"127.0.0.1:{bare_port}",
                    BARE_BROKER_UPSTREAM=f"127.0.0.1:{broker_port}", BARE_LINK_UPSTREAM=f"127.0.0.1:{link_port}")
        edge_process, edge_log = launch(stack, folder, "caddy", [caddy, "run", "--config", str(caddy_config),
                                                                 "--adapter", "caddyfile"], edge)
        wait_for(base + "/health/ready", edge_process, edge_log, context)

        def browser():
            return build_opener(HTTPCookieProcessor(CookieJar()), HTTPSHandler(context=context))

        login = base + "/oauth2/start?rd=%2Fauth%2Fconfirm"
        for mode in ("state", "nonce", "issuer", "audience", "expired", "email", "signature"):
            provider.mode = mode
            status = code(browser(), login)
            assert status in (400, 401, 403, 500), (mode, status)
        provider.mode = "valid"
        session = browser()
        with session.open(login, timeout=7) as response:
            assert b"Continue as invitee@example.test" in response.read()
        assert code(session, provider.callback) in (400, 403, 500)
        with session.open(Request(base + "/auth/login", method="POST",
            headers={"Origin": base, "Content-Type": "application/x-www-form-urlencoded"},
            data=urlencode({"invitation": invite}).encode()), timeout=7) as response:
            assert response.geturl() == base + "/workspaces/acme/issues"
            assert b"<h1" in response.read()
        link = base + "/oauth2-link/start?rd=%2Fauth%2Flink%2Fconfirm"
        provider.mode = "stale-auth"
        assert code(session, link) == 403
        provider.mode = "valid"
        with session.open(link, timeout=7) as response:
            html = response.read()
            assert b"Link additional@example.test" in html
            csrf = re.search(rb'name="csrf" value="([0-9a-f]{64})"', html)[1].decode()

        def link_post(csrf_value, subject):
            return Request(base + "/auth/link", method="POST",
                headers={"Origin": base, "Content-Type": "application/x-www-form-urlencoded"},
                data=urlencode({"csrf": csrf_value, "subject": subject}).encode())

        assert code(session, link_post("forged", "other-subject")) == 403
        assert code(session, link_post(csrf, "fixture-subject")) == 409
        with session.open(link_post(csrf, "other-subject"), timeout=7) as response:
            assert response.geturl() == base + "/account"
        assert code(session, link_post(csrf, "other-subject")) == 403
        anonymous = browser()
        forged = Request(base + "/auth/confirm", headers={"X-Bare-Broker": secret,
            "X-Bare-Subject": "fixture-subject", "X-Bare-Email": "invitee@example.test"})
        try:
            anonymous.open(forged, timeout=7)
        except HTTPError as error:
            assert error.code in (401, 403)
        else:
            raise AssertionError("forged identity passed the proxy")
        print("OIDC broker: signed login, PKCE, claims, replay, fresh account linking and session rotation pass")


if __name__ == "__main__":
    main()
