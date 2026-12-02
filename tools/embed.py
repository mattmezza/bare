#!/usr/bin/env python3
"""Generate embedded assets and the ordered migration table."""
import argparse
import json
from pathlib import Path
import re

SAFE_MIGRATION = re.compile(r"[0-9]{4}_[a-z0-9_]+\Z")


def data_array(symbol, path):
    raw = path.read_bytes()
    content = [f"static const char {symbol}[] = {{"]
    if b"\x00" in raw or len(raw) > 1024 * 1024:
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


def web(folder, css, htmx, features, file_script):
    lines = ["#include \"embedded.h\"", "#include \"bare_html.h\""]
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
    for name, path in assets:
        lines.extend(data_array(f"{name}_bytes", path))
        lines.append(f"const bare_str {name} = {{.data = {name}_bytes, .len = sizeof({name}_bytes) - 1}};")
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--migrations", type=Path)
    group.add_argument("--templates", type=Path)
    parser.add_argument("--feature-templates", type=Path)
    parser.add_argument("--css", type=Path)
    parser.add_argument("--htmx", type=Path)
    parser.add_argument("--file-script", type=Path)
    args = parser.parse_args()
    result = (migrations(args.migrations) if args.migrations else
              web(args.templates, args.css, args.htmx, args.feature_templates, args.file_script))
    args.output.write_text("/* Generated. Edit the source assets. */\n" + "\n".join(result) + "\n")


if __name__ == "__main__":
    main()
