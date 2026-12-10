#!/usr/bin/env python3
"""Generate embedded assets and the ordered migration table."""
import argparse
import gzip
import hashlib
import json
import mimetypes
from pathlib import Path
import re

SAFE_MIGRATION = re.compile(r"[0-9]{4}_[a-z0-9_]+\Z")
SAFE_ASSET = re.compile(r"[a-zA-Z0-9_][a-zA-Z0-9_.-]*\Z")
ASSET_TYPES = {
    ".css": "text/css; charset=utf-8",
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".mjs": "text/javascript; charset=utf-8",
    ".map": "application/json",
    ".wasm": "application/wasm",
    ".webmanifest": "application/manifest+json",
    ".woff2": "font/woff2",
}
COMPRESSIBLE_TYPES = {"application/json", "application/javascript", "application/manifest+json",
                      "application/wasm", "application/xml", "image/svg+xml"}


def data_array(symbol, path, raw=None, binary=False):
    if raw is None:
        raw = path.read_bytes()
    content = [f"static const char {symbol}[] = {{"]
    if not binary and (b"\x00" in raw or len(raw) > 1024 * 1024):
        raise SystemExit(f"{path}: expected a text asset of at most 1 MiB")
    for index in range(0, len(raw), 20):
        content.append("    " + ", ".join(f"(char)0x{byte:02x}" for byte in raw[index:index + 20]) + ",")
    content.extend(["    0,", "};"])
    return content


def migrations(folder):
    lines = ["#include \"embedded.h\""]
    entries = list(sorted(folder.glob("*.sql")))
    if not entries:
        raise SystemExit(f"{folder}: add at least one migration")
    manifest = folder / "steps.json"
    steps = json.loads(manifest.read_text()) if manifest.is_file() else {}
    if not isinstance(steps, dict) or set(steps) - {path.stem for path in entries}:
        raise SystemExit(f"{manifest}: use existing migration identifiers")
    for name, step in sorted(steps.items()):
        if (not isinstance(step, dict) or set(step) != {"symbol", "version"} or
            not isinstance(step["symbol"], str) or not re.fullmatch(r"[a-z][a-z0-9_]{0,79}", step["symbol"]) or
            not isinstance(step["version"], str) or not re.fullmatch(r"[A-Za-z0-9._-]{1,80}", step["version"])):
            raise SystemExit(f"{manifest}: {name}: invalid data step symbol or version")
        lines.append(f'extern bare_status {step["symbol"]}(bare_tx *);')
    ids = set()
    for index, path in enumerate(entries):
        if not SAFE_MIGRATION.fullmatch(path.stem) or path.stem[:4] in ids:
            raise SystemExit(f"{path}: expected a unique four-digit migration prefix")
        ids.add(path.stem[:4])
        lines.extend(data_array(f"migration_{index}", path))
    lines.append("const bare_migration app_migrations[] = {")
    for index, path in enumerate(entries):
        step = steps.get(path.stem)
        hook = f', .step_version = "{step["version"]}", .data_step = {step["symbol"]}' if step else ""
        lines.append(f'    {{.id = "{path.stem}", .sql = migration_{index}{hook}}},')
    lines.extend(["};", "const size_t app_migration_count = sizeof(app_migrations) / sizeof(*app_migrations);"])
    return lines


def template_paths(folder, features):
    entries = [*folder.glob("*.html")]
    if features is not None:
        entries.extend(features.glob("*/*.html"))
    entries.sort(key=lambda path: path.name)
    names = set()
    for path in entries:
        if not re.fullmatch(r"[a-z0-9_]+", path.stem):
            raise SystemExit(f"{path}: use template names containing lowercase letters, digits or underscores")
        if path.stem in names:
            raise SystemExit(f"{path}: duplicate template name {path.stem}")
        names.add(path.stem)
    return entries


def web(folder, css, htmx, features, file_script, alpine):
    lines = ["#include \"embedded.h\"", "#include \"bare_files.h\"", "#include \"bare_html.h\""]
    entries = template_paths(folder, features)
    for index, path in enumerate(entries):
        lines.extend(data_array(f"template_{index}", path))
    lines.append("static const bare_template templates[] = {")
    for index, path in enumerate(entries):
        lines.append(f'    {{.name = "{path.stem}", .content = {{.data = template_{index}, .len = sizeof(template_{index}) - 1}}}},')
    lines.extend(["};", "const bare_templates app_templates = {templates, sizeof(templates) / sizeof(*templates)};"])
    assets = [("app_css", css), ("app_htmx", htmx)]
    if file_script:
        assets.append(("app_file_script", file_script))
    if alpine:
        version = json.loads((alpine / "package.json").read_text())["version"]
        if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
            raise SystemExit(f"{alpine}: invalid Alpine version")
        assets.append(("app_alpine", alpine / "alpine.js"))
        lines.append(f'const char app_alpine_version[] = "{version}";')
    for name, path in assets:
        if path is not None:
            lines.extend(asset(name, path))
    return lines


def asset(name, path):
    """Embed bytes, a bare_str view and a bare_asset with a content ETag."""
    kind = "text/css" if path.suffix == ".css" else "text/javascript"
    lines, data, fields = asset_fields(name, path, kind + "; charset=utf-8")
    lines.append(f"const bare_str {name} = {data};")
    lines.append(f"const bare_asset {name}_asset = {fields};")
    return lines


def asset_fields(name, path, kind, *, binary=False, compress=True):
    raw = path.read_bytes()
    lines = data_array(f"{name}_bytes", path, raw, binary=binary)
    data = f"{{.data = {name}_bytes, .len = sizeof({name}_bytes) - 1}}"
    etag = hashlib.sha256(raw).hexdigest()[:16]
    encoded = ""
    if compress and len(raw) >= 1024:
        compressed = gzip.compress(raw, compresslevel=9, mtime=0)
        if len(compressed) < (len(raw) * 9 // 10 if binary else len(raw)):
            lines.extend(data_array(f"{name}_gzip", path, compressed, binary=True))
            encoded = f" .gzip = {{{name}_gzip, sizeof({name}_gzip) - 1}},"
    return lines, data, f'{{.content_type = "{kind}", .data = {data},{encoded} .etag = "\\"{etag}\\""}}'


def named_assets(paths):
    lines = ['#include "bare_files.h"']
    mime = mimetypes.MimeTypes()
    names = set()
    entries = []
    for index, path in enumerate(paths):
        name = path.name
        if not SAFE_ASSET.fullmatch(name):
            raise SystemExit(f"{path}: use an asset name with letters, digits, underscores, hyphens and dots")
        if name in names:
            raise SystemExit(f"{path}: duplicate asset name {name}")
        names.add(name)
        kind = ASSET_TYPES.get(path.suffix.lower())
        if kind is None:
            guessed, encoding = mime.guess_type(name)
            kind = "application/gzip" if encoding == "gzip" else (
                guessed if guessed and not encoding else "application/octet-stream")
        compress = kind.startswith("text/") or kind in COMPRESSIBLE_TYPES
        try:
            arrays, _, fields = asset_fields(f"asset_{index}", path, kind, binary=True, compress=compress)
        except OSError as error:
            raise SystemExit(f"{path}: expected a readable asset ({error.strerror})") from error
        lines.extend(arrays)
        entries.append(f'    {{.name = "{name}", .asset = {fields}}},')
    lines.extend(["const bare_named_asset app_assets[] = {", *entries, "};",
                  "const size_t app_asset_count = sizeof(app_assets) / sizeof(*app_assets);"])
    return lines


def mail(folder):
    lines = ['#include "mail_templates.h"']
    entries = []
    for template in sorted(path for path in folder.iterdir() if path.is_dir()):
        if not re.fullmatch(r"[a-z][a-z0-9_]*", template.name):
            raise SystemExit(f"{template}: use a lowercase mail template name")
        locales = sorted(path for path in template.iterdir() if path.is_dir())
        if not any(path.name == "en" for path in locales):
            raise SystemExit(f"{template}: add the fallback en locale")
        for locale in locales:
            if not re.fullmatch(r"[a-z]{2,3}(?:-[A-Z]{2})?", locale.name):
                raise SystemExit(f"{locale}: expected a locale such as en or pt-BR")
            fields = []
            for field, filename in (("subject", "subject.txt"), ("text", "text.txt"), ("html", "body.html")):
                path = locale / filename
                if field == "html" and not path.exists():
                    continue
                try:
                    raw = path.read_bytes()
                    raw.decode("utf-8")
                except (OSError, UnicodeDecodeError) as error:
                    raise SystemExit(f"{path}: expected a readable UTF-8 template ({error})") from error
                if field == "subject":
                    raw = raw.removesuffix(b"\n").removesuffix(b"\r")
                    if not raw or any(byte < 32 or byte == 127 for byte in raw):
                        raise SystemExit(f"{path}: expected a single nonempty subject line")
                symbol = f"mail_{len(entries)}_{field}"
                lines.extend(data_array(symbol, path, raw))
                fields.append(f".{field} = {{{symbol}, sizeof({symbol}) - 1}}")
            entries.append(f'    {{"{template.name}", "{locale.name}", {{{", ".join(fields)}}}}},')
    if not entries:
        raise SystemExit(f"{folder}: add a mail template with an English locale")
    lines.extend(["const app_mail_template app_mail_templates[] = {", *entries, "};",
                  "const size_t app_mail_template_count = sizeof(app_mail_templates) / sizeof(*app_mail_templates);"])
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--migrations", type=Path)
    group.add_argument("--templates", type=Path)
    group.add_argument("--mail", type=Path)
    group.add_argument("--assets", type=Path, nargs="+", metavar="FILE",
                       help="embed an explicit list of browser assets by basename")
    parser.add_argument("--feature-templates", type=Path)
    parser.add_argument("--css", type=Path)
    parser.add_argument("--htmx", type=Path)
    parser.add_argument("--file-script", type=Path)
    parser.add_argument("--alpine", type=Path)
    args = parser.parse_args()
    result = (migrations(args.migrations) if args.migrations else
              mail(args.mail) if args.mail else
              named_assets(args.assets) if args.assets else
              web(args.templates, args.css, args.htmx, args.feature_templates, args.file_script, args.alpine))
    args.output.write_text("/* Generated. Edit the source assets. */\n" + "\n".join(result) + "\n")


if __name__ == "__main__":
    main()
