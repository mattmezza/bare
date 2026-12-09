#!/usr/bin/env python3
"""Verify bare with disposable Dex, Mailpit and RustFS services on Linux loopback."""

import argparse
import base64
from contextlib import ExitStack
from html.parser import HTMLParser
from http.cookiejar import CookieJar
import json
import os
from pathlib import Path
import re
import secrets
import sqlite3
import ssl
import subprocess
from tempfile import TemporaryDirectory
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode, urljoin, urlsplit
from urllib.request import build_opener, HTTPCookieProcessor, HTTPSHandler, Request, urlopen

from oidc_smoke import ROOT, code, launch, port, wait_for
from tls_smoke import certificates

DEX = "ghcr.io/dexidp/dex@sha256:65b72ca0f4b0bf6d4ada84ec21da8851782563404ac7b8f926923d27ceced9ab"
MAILPIT = "axllent/mailpit@sha256:6abc8e633df15eaf785cfcf38bae48e66f64beecdc03121e249d0f9ec15f0707"
RUSTFS = "rustfs/rustfs@sha256:69bd3c4d8d79b74723bfd68c9fbd9085155d4d4b44a5a136d87502f3075cc68c"


def docker(stack, folder, image, arguments, *, environment=None, entrypoint=None):
    command = ["docker", "run", "--rm", "-d", "--network", "host", "--user", f"{os.getuid()}:{os.getgid()}",
               "--mount", f"type=bind,src={folder},dst=/fixture", "--cap-drop=ALL"]
    if entrypoint:
        command.extend(["--entrypoint", entrypoint])
    env = dict(os.environ, **(environment or {}))
    for name in environment or {}:
        command.extend(["-e", name])
    container = subprocess.check_output(command + [image, *arguments], env=env, text=True, timeout=100).strip()
    stack.callback(subprocess.run, ["docker", "rm", "-f", container],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15)
    return container


def wait_service(container, url, context=None):
    opener = build_opener(HTTPSHandler(context=context))
    deadline = time.monotonic() + 35
    while time.monotonic() < deadline:
        try:
            with opener.open(url, timeout=1) as response:
                return response.read()
        except (URLError, OSError):
            time.sleep(0.25)
    log = subprocess.run(["docker", "logs", "--tail", "20", container], capture_output=True, text=True)
    raise AssertionError(f"service did not start at {url}: {log.stdout}\n{log.stderr}")


def bcrypt(text):
    return subprocess.check_output(["mkpasswd", "--method=bcrypt", "--rounds=10", "--stdin"], input=text + "\n",
                                   text=True, timeout=5).strip()


class LoginForm(HTMLParser):
    def __init__(self):
        super().__init__()
        self.action = None
        self.fields = None
        self.login = None

    def handle_starttag(self, tag, attrs):
        values = dict(attrs)
        if tag == "form" and values.get("method", "").lower() == "post":
            self.action = values.get("action", "")
            self.fields = {}
        if tag == "input" and self.fields is not None and values.get("name"):
            self.fields[values["name"]] = values.get("value", "")

    def handle_endtag(self, tag):
        if tag == "form" and self.fields is not None:
            if "login" in self.fields and "password" in self.fields:
                self.login = self.action, self.fields
            self.fields = None


def dex_login(browser, url, issuer, email, password):
    with browser.open(url, timeout=10) as response:
        form_url = response.geturl()
        assert form_url.startswith(issuer + "/"), form_url
        document = LoginForm()
        document.feed(response.read().decode())
    assert document.login is not None, "Dex password form unavailable"
    action, fields = document.login
    target = urljoin(form_url, action)
    assert target.startswith(issuer + "/"), target
    fields.update(login=email, password=password)
    try:
        with browser.open(Request(target, data=urlencode(fields).encode()), timeout=10) as response:
            return response.geturl(), response.read()
    except HTTPError as error:
        body = re.sub(r"<[^>]*>", " ", error.read(16384).decode(errors="replace"))
        detail = " ".join(body.split())
        raise AssertionError(f"Dex login returned {error.code} at {urlsplit(error.url).path}: {detail[-300:]}") from None


def oidc(app, broker, caddy, folder, cert, key, stack, mail=None):
    dex_port, app_port, broker_port, link_port, edge_port = (port() for _ in range(5))
    issuer = f"https://127.0.0.1:{dex_port}/dex"
    base = f"https://127.0.0.1:{edge_port}"
    client_secret, gateway_key, password = (secrets.token_hex(24) for _ in range(3))
    invitee, secondary = "invitee@example.test", "additional@example.test"
    context = ssl.create_default_context(cafile=cert)
    config = {
        "issuer": issuer, "storage": {"type": "memory"},
        "web": {"https": f"127.0.0.1:{dex_port}", "tlsCert": "/fixture/cert.pem", "tlsKey": "/fixture/key.pem"},
        "oauth2": {"skipApprovalScreen": True, "responseTypes": ["code"]},
        "enablePasswordDB": True,
        "staticClients": [{"id": "bare-dex", "name": "bare staging", "secret": client_secret,
                           "redirectURIs": [base + prefix + "/callback" for prefix in ("/oauth2", "/oauth2-link")]}],
        "staticPasswords": [{"email": email, "username": email.split("@")[0], "hash": bcrypt(password), "userID": uid}
                            for email, uid in ((invitee, "bare-invited"), (secondary, "bare-secondary"))],
    }
    (folder / "dex.yaml").write_text(json.dumps(config))
    dex = docker(stack, folder, DEX, ["dex", "serve", "/fixture/dex.yaml"])
    wait_service(dex, issuer + "/.well-known/openid-configuration", context)

    env = dict(os.environ, BARE_DB=str(folder / "oidc.db"), BARE_HOST=urlsplit(base).netloc,
               BARE_ORIGIN=base, BARE_LISTEN=f"127.0.0.1:{app_port}", BARE_BROKER_KEY=gateway_key,
               BARE_OIDC_ISSUER=issuer, BARE_ACCOUNT_LINK="1", BARE_LOG_REQUESTS="0")

    if mail:
        settings, _ = mail
        env.update(settings, BARE_INVITE_MAIL_KEY=secrets.token_hex(32))

    def cli(*arguments):
        return subprocess.check_output([app, *arguments], env=env, text=True, timeout=10).strip()

    cli("migrate", "apply")
    cli("bootstrap", "acme", "Acme", issuer, "fixture-owner", "owner@example.test")
    cli("bootstrap", "other", "Other", issuer, "other-owner", "other@example.test")
    invitation = cli("invite", "acme", invitee, "member")
    if mail:
        _, inbox = mail
        failed = subprocess.run([app, "doctor", "--probe"], env=dict(env, BARE_SMTP_PASSWORD="wrong"),
                                capture_output=True, text=True, timeout=10)
        assert failed.returncode and "SMTP probe fail" in failed.stdout
        assert "SMTP probe ok" in cli("doctor", "--probe")
        cli("worker", "--once")
        with urlopen(inbox, timeout=5) as response:
            entries = json.load(response)["messages"]
        assert len(entries) == 1 and entries[0]["Subject"] == "Your bare workspace invitation"
        with urlopen(inbox.rsplit("/", 1)[0] + "/message/" + entries[0]["ID"], timeout=5) as response:
            message = json.load(response)
        assert message["To"][0]["Address"] == invitee
        assert base + "/sign-in" in message["Text"]
        received = re.search(r"Invitation code: ([0-9a-f]{64})", message["Text"])[1]
        assert f'href="{base}/sign-in"' in message["HTML"] and received in message["HTML"]
        assert received == invitation
        with sqlite3.connect(env["BARE_DB"]) as database:
            archived = database.execute("SELECT payload FROM bare_jobs WHERE kind='send_invitation'").fetchone()[0]
        assert received not in archived
        invitation = received
        print("Team starter: authenticated SMTP invitation arrives through mandatory STARTTLS")
    launch(stack, folder, "bare", [app, "serve"], env)

    for name, prefix, address in (("signin", "/oauth2", broker_port), ("link", "/oauth2-link", link_port)):
        flags = ["--prompt=login", "--set-authorization-header"] if name == "link" else []
        process, log = launch(stack, folder, name, [broker, "--provider=oidc", f"--oidc-issuer-url={issuer}",
            "--client-id=bare-dex", f"--client-secret={client_secret}", f"--proxy-prefix={prefix}",
            f"--redirect-url={base}{prefix}/callback", f"--http-address=127.0.0.1:{address}",
            f"--cookie-name=_{name}", "--cookie-secret=" + base64.urlsafe_b64encode(secrets.token_bytes(32)).decode(),
            "--cookie-secure", "--email-domain=*", "--upstream=static://202", "--set-xauthrequest",
            "--reverse-proxy", "--skip-provider-button", "--insecure-oidc-skip-nonce=false",
            "--approval-prompt=auto", "--code-challenge-method=S256", f"--provider-ca-file={cert}", *flags])
        wait_for(f"http://127.0.0.1:{address}/ping", process, log)

    config_file = folder / "Caddyfile"
    config_file.write_text("{\n    admin off\n    auto_https disable_redirects\n}\n" +
        (ROOT / "config/Caddyfile").read_text().replace(
            "{$BARE_EDGE_HOST:issues.example.com} {", f"{base} {{\n    tls {cert} {key}"))
    edge_env = dict(env, BARE_WEB_UPSTREAM=f"127.0.0.1:{app_port}",
                    BARE_BROKER_UPSTREAM=f"127.0.0.1:{broker_port}", BARE_LINK_UPSTREAM=f"127.0.0.1:{link_port}")
    edge, log = launch(stack, folder, "caddy", [caddy, "run", "--config", str(config_file),
                                              "--adapter", "caddyfile"], edge_env)
    wait_for(base + "/health/ready", edge, log, context)

    def browser():
        return build_opener(HTTPCookieProcessor(CookieJar()), HTTPSHandler(context=context))

    def submit(client, path, **fields):
        return client.open(Request(base + path, headers={"Origin": base},
                                   data=urlencode(fields).encode()), timeout=10)

    primary = browser()
    start = base + "/oauth2/start?rd=%2Fauth%2Fconfirm"
    try:
        url, html = dex_login(primary, start, issuer, invitee, password)
    except AssertionError:
        subprocess.run(["docker", "logs", "--tail", "12", dex], check=False, timeout=5)
        raise
    assert url.endswith("/auth/confirm") and b"Continue as invitee@example.test" in html, (
        urlsplit(url).path, re.search(rb"<title>(.*?)</title>", html, re.S)[1])
    with submit(primary, "/auth/login", invitation=invitation) as response:
        assert response.geturl().endswith("/workspaces/acme/issues")
    with primary.open(base + "/workspaces/acme/issues", timeout=10) as response:
        page = response.read()
    csrf = re.search(rb'name="csrf" value="([0-9a-f]{64})"', page)[1].decode()
    with submit(primary, "/workspaces/acme/issues", csrf=csrf, issue_id="staging", title="Live identity") as response:
        assert b"Live identity" in response.read()
    assert code(primary, base + "/workspaces/other/issues") == 404

    link = base + "/oauth2-link/start?rd=%2Fauth%2Flink%2Fconfirm"
    url, html = dex_login(primary, link, issuer, secondary, password)
    assert url.endswith("/auth/link/confirm") and b"Link additional@example.test" in html, urlsplit(url).path
    csrf = re.search(rb'name="csrf" value="([0-9a-f]{64})"', html)[1].decode()
    subject = re.search(rb'name="subject" value="([A-Za-z0-9_-]+)"', html)[1].decode()
    with submit(primary, "/auth/link", csrf=csrf, subject=subject) as response:
        assert response.geturl().endswith("/account")
    assert code(primary, Request(base + "/auth/link", headers={"Origin": base},
        data=urlencode({"csrf": csrf, "subject": subject}).encode())) == 403

    linked = browser()
    _, html = dex_login(linked, start, issuer, secondary, password)
    assert b"Continue as additional@example.test" in html
    with submit(linked, "/auth/login") as response:
        assert response.geturl().endswith("/workspaces/acme/issues")
        assert b"Live identity" in response.read()
    print("Dex: real authorization-code sign-in, invitation, fresh account linking and re-sign-in pass")


def drivers(app, probe, folder, cert, key, stack):
    context = ssl.create_default_context(cafile=cert)
    mail_smtp, mail_http, starttls_port, starttls_http, object_port = (port() for _ in range(5))
    user, password = "bare-probe", secrets.token_hex(24)
    (folder / "smtp.passwd").write_text(f"{user}:{bcrypt(password)}\n")
    mail = docker(stack, folder, MAILPIT, [], environment={
        "MP_SMTP_BIND_ADDR": f"127.0.0.1:{mail_smtp}", "MP_UI_BIND_ADDR": f"127.0.0.1:{mail_http}",
        "MP_SMTP_TLS_CERT": "/fixture/cert.pem", "MP_SMTP_TLS_KEY": "/fixture/key.pem",
        "MP_SMTP_REQUIRE_TLS": "true", "MP_SMTP_AUTH_FILE": "/fixture/smtp.passwd",
    })
    inbox = f"http://127.0.0.1:{mail_http}/api/v1/messages"
    wait_service(mail, inbox)
    env = dict(os.environ, BARE_TEST_SMTP=f"smtps://127.0.0.1:{mail_smtp}", BARE_TEST_CA=cert,
               BARE_TEST_USER=user, BARE_TEST_PASSWORD=password,
               BARE_TEST_FROM="sender@example.test", BARE_TEST_TO="recipient@example.test")
    subprocess.run([probe, "smtp"], env=env, check=True, timeout=10)
    with urlopen(inbox, timeout=5) as response:
        messages = json.load(response)["messages"]
    assert len(messages) == 1 and messages[0]["Subject"] == "bare driver fixture"
    with urlopen(inbox.rsplit("/", 1)[0] + "/message/" + messages[0]["ID"], timeout=5) as response:
        message = json.load(response)
    assert "mail fixture content" in message["Text"] and message["To"][0]["Address"] == "recipient@example.test"
    denied = subprocess.run([probe, "smtp"], env=dict(env, BARE_TEST_PASSWORD="wrong"),
                            capture_output=True, timeout=10)
    assert denied.returncode != 0
    print("Mailpit: authenticated SMTPS delivery reached the inbox and rejected a bad password")

    starttls = docker(stack, folder, MAILPIT, [], environment={
        "MP_SMTP_BIND_ADDR": f"127.0.0.1:{starttls_port}", "MP_UI_BIND_ADDR": f"127.0.0.1:{starttls_http}",
        "MP_SMTP_TLS_CERT": "/fixture/cert.pem", "MP_SMTP_TLS_KEY": "/fixture/key.pem",
        "MP_SMTP_REQUIRE_STARTTLS": "true", "MP_SMTP_AUTH_FILE": "/fixture/smtp.passwd",
    })
    starttls_inbox = f"http://127.0.0.1:{starttls_http}/api/v1/messages"
    wait_service(starttls, starttls_inbox)
    mail_settings = {"BARE_MAIL_DRIVER": "smtp", "BARE_MAIL_FROM": "sender@example.test",
                     "BARE_SMTP_ENDPOINT": f"smtp://127.0.0.1:{starttls_port}", "BARE_SMTP_CA": cert,
                     "BARE_SMTP_USERNAME": user, "BARE_SMTP_PASSWORD": password}

    for path in ("certs", "objects"):
        (folder / path).mkdir()
    (folder / "certs" / "rustfs_cert.pem").write_bytes(Path(cert).read_bytes())
    private_key = folder / "certs" / "rustfs_key.pem"
    private_key.write_bytes(Path(key).read_bytes())
    private_key.chmod(0o600)
    object_service = docker(stack, folder, RUSTFS, ["rustfs"], environment={
        "RUSTFS_VOLUMES": "/fixture/objects", "RUSTFS_ADDRESS": f"127.0.0.1:{object_port}",
        "RUSTFS_ACCESS_KEY": user, "RUSTFS_SECRET_KEY": password, "RUSTFS_TLS_PATH": "/fixture/certs",
        "RUSTFS_CONSOLE_ENABLE": "false", "RUSTFS_OBS_LOG_DIRECTORY": "",
    })
    object_url = f"https://127.0.0.1:{object_port}"
    wait_service(object_service, object_url + "/health/ready", context)
    bucket = object_url + "/bare-verification"
    subprocess.run(["curl", "--silent", "--show-error", "--fail", "--cacert", cert,
                    "--aws-sigv4", "aws:amz:us-east-1:s3", "--config", "-", "-X", "PUT", bucket],
                   input=f'user = "{user}:{password}"\n', text=True, check=True, timeout=10)
    test = dict(env, BARE_TEST_S3=bucket, BARE_TEST_S3_REGION="us-east-1", BARE_TEST_S3_KEY="verified-object")
    subprocess.run([probe, "s3"], env=test, check=True, timeout=10)
    denied = subprocess.run([probe, "s3"], env=dict(test, BARE_TEST_PASSWORD="wrong"),
                            capture_output=True, timeout=10)
    assert denied.returncode != 0
    assert code(build_opener(HTTPSHandler(context=context)), bucket + "/verified-object") == 403
    print("RustFS: signed PUT, GET and ranged GET agree byte for byte, and private access denies other credentials")

    uploads = folder / "uploads"
    uploads.mkdir(mode=0o700)
    app_port = port()
    base = f"http://127.0.0.1:{app_port}"
    app_env = dict(os.environ, BARE_DB=str(folder / "files.db"), BARE_LISTEN=f"127.0.0.1:{app_port}",
                   BARE_UPLOAD_DIR=str(uploads), BARE_S3_ENDPOINT=bucket, BARE_S3_CA=cert,
                   BARE_S3_ACCESS_KEY=user, BARE_S3_SECRET_KEY=password, BARE_LOG_REQUESTS="0")

    def command(*args):
        return subprocess.check_output([app, *args], env=app_env, text=True, timeout=10).strip()

    command("migrate", "apply")
    for workspace in ("one", "two"):
        command("bootstrap", workspace, workspace, "https://example.test", workspace, workspace + "@example.test")
    member = command("token", "one", "1")
    outsider = command("token", "two", "2")
    assert "S3 probe ok" in command("doctor", "--probe")
    server, log = launch(stack, folder, "files", [app, "serve"], app_env)
    wait_for(base + "/health/ready", server, log)
    opener = build_opener()
    path = base + "/api/workspaces/one/files/document"
    content = bytes(range(256)) * 640
    headers = {"Authorization": "Bearer " + member, "Content-Type": "application/octet-stream", "Origin": base}
    with opener.open(Request(path, method="PUT", data=content, headers=headers), timeout=10) as response:
        assert json.load(response)["bytes"] == len(content)
    with sqlite3.connect(app_env["BARE_DB"]) as database:
        name, backend = database.execute("SELECT storage_key,backend FROM workspace_files").fetchone()
        assert backend == "s3" and not database.execute("SELECT 1 FROM bare_jobs").fetchone()
    assert code(build_opener(HTTPSHandler(context=context)), bucket + "/" + name) == 403
    with opener.open(Request(path + "/download", headers=headers | {"Range": "bytes=50-83"}), timeout=10) as response:
        assert response.status == 206 and response.read() == content[50:84]
    assert code(opener, Request(path + "/download", headers={"Authorization": "Bearer " + outsider})) == 404
    assert code(opener, Request(path, method="DELETE", headers=headers)) == 200
    assert code(opener, Request(path + "/download", headers=headers)) == 404
    command("worker", "--once")
    with sqlite3.connect(app_env["BARE_DB"]) as database:
        assert database.execute("SELECT state FROM bare_jobs WHERE kind='workspace_s3_delete'").fetchone() == ("done",)
    def object_status(key):
        check = subprocess.run(["curl", "--silent", "--show-error", "--cacert", cert, "--aws-sigv4",
                                "aws:amz:us-east-1:s3", "--config", "-", "--output", os.devnull,
                                "--write-out", "%{http_code}", bucket + "/" + key],
                               input=f'user = "{user}:{password}"\n', text=True, capture_output=True, check=True, timeout=10)
        return int(check.stdout)

    assert object_status(name) == 404
    with sqlite3.connect(app_env["BARE_DB"]) as database:
        database.execute("CREATE TRIGGER reject_attachment BEFORE INSERT ON workspace_files "
                         "BEGIN SELECT RAISE(ABORT,'fixture'); END")
    aborted = Request(path + "-aborted", method="PUT", data=content, headers=headers)
    assert code(opener, aborted) >= 400
    with sqlite3.connect(app_env["BARE_DB"]) as database:
        detached = database.execute("SELECT payload FROM bare_jobs WHERE state='pending'").fetchone()[0]
        assert not database.execute("SELECT 1 FROM workspace_files").fetchone()
        database.execute("UPDATE bare_jobs SET available_at=0 WHERE state='pending'")
    assert object_status(detached) == 200
    command("worker", "--once")
    assert object_status(detached) == 404
    assert not list(uploads.iterdir())
    print("Team starter: private RustFS upload, scoped ranges, object removal and recovery after rollback pass")
    return mail_settings, starttls_inbox


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("probe", type=Path)
    parser.add_argument("broker", type=Path)
    parser.add_argument("caddy", type=Path)
    parser.add_argument("--only", choices=("oidc", "drivers"))
    args = parser.parse_args()
    with TemporaryDirectory(prefix="bare-service-") as directory, ExitStack() as stack:
        folder = Path(directory).resolve()
        cert, key = certificates(folder)
        app = str(args.app.resolve())
        mail = drivers(app, str(args.probe.resolve()), folder, cert, key, stack) if args.only != "oidc" else None
        if args.only != "drivers":
            oidc(app, str(args.broker.resolve()), str(args.caddy.resolve()), folder, cert, key, stack, mail)


if __name__ == "__main__":
    main()
