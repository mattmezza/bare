#!/usr/bin/env python3
"""bare project tooling."""
import argparse
import os
from pathlib import Path
import secrets
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request

FILE = Path(__file__).resolve()
ROOT = FILE.parents[1]
VERSION = "0.9.4"
STARTERS = {
    "minimal": "a small C server and a route test (default)",
    "rest-api": "typed JSON, bearer authentication, SQLite, and OpenAPI",
    "webmaster": "HTML, htmx, SQLite, Tailwind, and Alpine",
    "team": "the issue tracker with sign-in, workspaces, and jobs",
}


def invoke(*args, cwd=None, env=None, stdout=None):
    return subprocess.run(args, cwd=cwd, env=env, check=True, stdout=stdout)


def make(folder, out, *targets, profile="native", extra=(), stdout=None):
    args = ("make", "--no-print-directory", f"-j{min(8, os.cpu_count() or 1)}",
            f"BARE_HOME={ROOT}", f"BUILD={out}", f"PROFILE={profile}", *extra, *targets)
    return invoke(*args, cwd=folder, stdout=stdout)


def scaffold(path, starter):
    if path.exists():
        raise SystemExit(f"{path}: destination already exists")
    ignore = shutil.ignore_patterns("build", "*.db*")
    source = ROOT / "starters"
    if starter in ("rest-api", "webmaster"):
        shutil.copytree(source / "minimal", path, ignore=ignore)
        shutil.copytree(source / starter, path, ignore=ignore, dirs_exist_ok=True)
    else:
        shutil.copytree(source / starter, path, ignore=ignore)
    makefile = path / "Makefile"
    makefile.write_text(makefile.read_text().replace("BARE_HOME ?= ../..", f"BARE_HOME ?= {ROOT}", 1))
    (path / ".gitignore").write_text("/build/\n/*.db*\n/mail/\n/files/\n/exports/\n")
    install_skill(path)
    print(f"Created {path} from {starter}. Run 'cd {shlex.quote(str(path))} && bare test'.")


def install_skill(path):
    skills = path / ".agents/skills/bare"
    if skills.exists():
        raise SystemExit(f"{skills}: skill already exists")
    shutil.copytree(ROOT / "skills/bare", skills)
    team_source = f"{ROOT}/starters/team/" if (path / "starter.mk").is_file() else "../../../../"
    for recipe in (skills / "references").glob("*.md"):
        body = recipe.read_text().replace("../../../starters/team/", team_source)
        for directory in ("config", "examples", "docs", "include", "tools", "tests"):
            body = body.replace(f"../../../{directory}/", f"{ROOT}/{directory}/")
        recipe.write_text(body)



def project():
    current = Path.cwd()
    if (current / "contracts.json").is_file() and (current / "Makefile").is_file():
        return current
    raise SystemExit("Run this command in a bare project containing contracts.json and Makefile.")


def fingerprint(files):
    result = {}
    for path in files:
        try:
            metadata = path.stat()
        except FileNotFoundError:
            continue
        result[path] = (metadata.st_mtime_ns, metadata.st_size)
    return result


def changes(folder, watch):
    return (
        fingerprint([*folder.glob("*.c"), *folder.glob("*.h"), folder / "Makefile", folder / "starter.mk",
                     *folder.glob("features/**/*.c"), *folder.glob("features/**/*.h"),
                     *folder.glob("features/**/*.inc"),
                     *folder.glob("mail_templates/*/*/*"),
                     *folder.glob("assets/*.js"),
                     *(path for pattern in watch for path in folder.glob(pattern) if path.is_file()),
                     folder / "contracts.json", *ROOT.glob("src/**/*.c"), *ROOT.glob("src/**/*.h"),
                     *ROOT.glob("include/*.h"), *ROOT.glob("tools/scaffolds/reload/*.[ch]")]),
        fingerprint([*folder.glob("templates/*.html"), *folder.glob("features/*/*.html"),
                     *folder.glob("assets/*.css")]),
        fingerprint([*folder.glob("migrations/*.sql"), folder / "migrations/steps.json"]),
    )


def update_assets(folder, out, live):
    from embed import template_paths

    generation = secrets.token_hex(12)
    snapshot = live / generation
    snapshot.mkdir(mode=0o700)
    for template in template_paths(folder / "templates", folder / "features"):
        shutil.copyfile(template, snapshot / template.name)
    shutil.copyfile(out / "app.css", snapshot / "app.css")
    latest = live / ".latest"
    latest.write_text(generation)
    latest.replace(live / "CURRENT")
    for previous in live.iterdir():
        if previous.is_dir() and previous != snapshot and time.time() - previous.stat().st_mtime > 20:
            shutil.rmtree(previous)
    return generation


def prepare_port(address):
    if not address.startswith("127.0.0.1:") or address.count(":") != 1:
        raise SystemExit("bare dev requires BARE_LISTEN=127.0.0.1:PORT.")
    port = int(address.split(":")[1])
    if port == 0:
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            port = listener.getsockname()[1]
    return f"127.0.0.1:{port}"


def stop(child):
    if child and child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=10)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()


def ready(child, address):
    deadline = time.monotonic() + 8
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    while time.monotonic() < deadline and child.poll() is None:
        try:
            with opener.open(f"http://{address}/health/ready", timeout=0.3) as response:
                if response.status == 200:
                    return True
        except (OSError, urllib.error.URLError):
            time.sleep(0.08)
    return False


def dev(folder, watch):
    from tempfile import TemporaryDirectory

    def interrupted(*_):
        raise KeyboardInterrupt

    signal.signal(signal.SIGTERM, interrupted)
    build = folder / "build/dev/compile"
    browser = (folder / "assets/app.css").is_file()
    address = prepare_port(os.environ.get("BARE_LISTEN", "127.0.0.1:8080"))
    environment = dict(os.environ, BARE_LISTEN=address, BARE_HOST=address,
                       BARE_ORIGIN=f"http://{address}", BARE_STANDALONE="0",
                       BARE_RELOAD_SECRET=secrets.token_hex(32))
    child = None
    with TemporaryDirectory(prefix="bare-dev-") as runtime:
        run = Path(runtime)
        live = run / "assets"
        live.mkdir(mode=0o700)
        environment["BARE_DEV_ROOT"] = str(live)

        def launch(binary, quiet=False):
            process = subprocess.Popen([binary, "serve"], cwd=folder, env=environment)
            if ready(process, address):
                return process
            stop(process)
            if not quiet:
                print("App failed its readiness check. Inspect its diagnostics above.", file=sys.stderr)
            return None

        def install_build():
            candidate = run / secrets.token_hex(12)
            shutil.copy2(build / "app", candidate)
            return candidate

        def rebuild(compile_code):
            target = "all" if compile_code else str(build / "app.css")
            try:
                make(folder, build, target, extra=("DEV=1", "TESTING=0"))
                if compile_code:
                    invoke(str(build / "app"), "check", cwd=folder)
                return True
            except subprocess.CalledProcessError:
                print("Build failed. Waiting for another edit.", file=sys.stderr, flush=True)
                return False

        try:
            good = None
            state = changes(folder, watch)
            if rebuild(True):
                good = install_build()
                if browser:
                    update_assets(folder, build, live)
                child = launch(good)
            while True:
                time.sleep(0.2)
                updated = changes(folder, watch)
                if updated == state:
                    continue
                while True:
                    time.sleep(0.25)
                    next_state = changes(folder, watch)
                    if next_state == updated:
                        break
                    updated = next_state
                source_changed, asset_changed, migration_changed = [a != b for a, b in zip(state, updated)]
                state = updated
                if migration_changed:
                    print("Migrations changed. Run 'bare build', then review with './build/app migrate plan' "
                          "and apply with './build/app migrate apply'. Restart bare dev to load the new migrations.",
                          file=sys.stderr, flush=True)
                if not source_changed and not (browser and asset_changed):
                    continue
                # Compile first. The live child and generation stay intact on compile failures.
                if source_changed or child is None:
                    if not rebuild(True):
                        continue
                    candidate = install_build()
                    stop(child)
                    child = launch(candidate)
                    if not child:
                        candidate.unlink()
                        child = launch(good, quiet=True) if good else None
                        continue
                    if good:
                        good.unlink()
                    good = candidate
                elif not rebuild(False):
                    continue
                if browser:
                    generation = update_assets(folder, build, live)
                    print(f"Reload generation {generation}", flush=True)
        except KeyboardInterrupt:
            pass
        finally:
            stop(child)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", action="version", version=f"bare {VERSION}")
    subs = parser.add_subparsers(dest="verb", required=True)
    new = subs.add_parser("new", description="Choose a starter:\n" + "\n".join(
        f"  {name:<10} {description}" for name, description in STARTERS.items()
    ), formatter_class=argparse.RawDescriptionHelpFormatter)
    new.add_argument("path", type=Path)
    new.add_argument("--starter", default="minimal", choices=STARTERS)
    build = subs.add_parser("build")
    build.add_argument("--profile", default="native", choices=("native", "api", "static"))
    build.add_argument("--network", action="store_true", help="include SMTP, S3, HTTPS webhooks and OTLP trace export")
    build.add_argument("--images", action="store_true", help="include PNG and JPEG thumbnail decoding")
    for verb in ("check", "test"):
        command = subs.add_parser(verb)
        command.add_argument("--profile", default="native", choices=("native", "api"))
        command.add_argument("--images", action="store_true", help="include PNG and JPEG thumbnail decoding")
    explain = subs.add_parser("explain")
    explain.add_argument("kind", choices=("route",))
    explain.add_argument("method", choices=("GET", "POST", "PUT", "PATCH", "DELETE"))
    explain.add_argument("path")
    explain.add_argument("--json", action="store_true")
    development = subs.add_parser("dev")
    development.add_argument("--watch", action="append", default=[], metavar="GLOB",
                             help="rebuild when a file matching this project-relative glob changes (repeatable)")
    doctor = subs.add_parser("doctor")
    doctor.add_argument("--profile", default="native", choices=("native", "api", "static"))
    doctor.add_argument("--probe", action="store_true", help="check the configured SMTP relay and S3 bucket")
    demo = subs.add_parser("demo", help="seed a fresh demo database for a team app")
    demo.add_argument("--output", type=Path, help="database path, defaults to build/demo.db")
    skill = subs.add_parser("skill")
    skill.add_argument("action", choices=("install",))
    schema = subs.add_parser("schema")
    schema.add_argument("action", choices=("diff",))
    schema.add_argument("before", type=Path)
    schema.add_argument("after", type=Path)
    generate = subs.add_parser("generate")
    generate.add_argument("kind", choices=("crud",))
    generate.add_argument("name")
    generate.add_argument("--field", action="append", required=True)
    args = parser.parse_args()
    if args.verb == "new":
        scaffold(args.path, args.starter)
        return
    if args.verb == "schema":
        from schema import diff_models
        diff_models(args.before, args.after)
        return
    folder = project()
    if args.verb in ("generate", "demo") and (folder / "starter.mk").is_file():
        raise SystemExit(f"bare {args.verb} requires a team project. Create one with bare new NAME --starter team.")
    if args.verb == "skill":
        install_skill(folder)
        return
    if args.verb == "generate":
        from schema import write_crud
        write_crud(folder, args.name, args.field)
        return
    if args.verb == "dev":
        if any(not pattern or Path(pattern).is_absolute() for pattern in args.watch):
            development.error("--watch expects a glob relative to the project")
        dev(folder, args.watch)
        return
    profile = getattr(args, "profile", "native")
    out = folder / "build" if folder != ROOT / "starters/team" else ROOT / "build/team"
    if profile == "api":
        out = out / "api"
    if args.verb == "demo":
        database = args.output.resolve() if args.output else out / "demo.db"
        if database.exists() or database.is_symlink():
            raise SystemExit(f"{database} already exists. Pass --output for a new file.")
        make(folder, out, "all", str(out / "app-test"), extra=("DEV=0", "TESTING=0"))
        invoke(str(out / "app-test"), "--seed", str(database), cwd=folder)
        print(f"Seeded {database}. Acme owner is user 1, Acme member is user 3, and Other owner is user 2.")
        print(f"Use this database with export BARE_DB={shlex.quote(str(database))}")
        return
    if args.verb == "doctor":
        if profile == "static":
            out = folder / "build/static"
        app = out / "app"
        if not app.is_file():
            raise SystemExit(f"Build the app first with 'bare build --profile {profile}'.")
        invoke(str(app), "doctor", *(("--probe",) if args.probe else ()), cwd=folder)
        return
    if profile == "static":
        env = dict(os.environ)
        if args.network:
            env["BARE_STATIC_NETWORK"] = "1"
        if args.images:
            env["BARE_STATIC_IMAGES"] = "1"
        invoke("bash", str(ROOT / "tools/static.sh"), str(folder), env=env)
        return
    target = args.verb if args.verb in ("check", "test") else "all"
    drivers = tuple(option for flag, option in (("network", "NETWORK=1"), ("images", "IMAGES=1"))
                    if getattr(args, flag, False))
    make(folder, out, target, profile=profile, extra=("DEV=0", "TESTING=0", *drivers),
         stdout=sys.stderr if args.verb == "explain" else None)
    if args.verb == "explain":
        invoke(str(out / "app"), "explain", args.kind, args.method, args.path, "--json", cwd=folder)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        raise SystemExit(error.returncode) from None
    except (OSError, ValueError) as error:
        raise SystemExit(str(error)) from None
