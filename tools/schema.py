"""Create editable CRUD contracts and reviewable SQLite migration drafts."""
import json
from pathlib import Path
import re

NAME = re.compile(r"[a-z][a-z0-9_]{0,39}\Z")
SQL_TYPE = {"text": "TEXT", "i64": "INTEGER", "bool": "INTEGER"}
RESERVED = {"workspace_id", "resource_id", "author_id", "csrf"}


def require_name(name):
    if not NAME.fullmatch(name):
        raise SystemExit(f"{name!r}: expected a lowercase identifier of up to 40 characters")
    return name


def parse_field(value):
    parts = value.split(":")
    name = require_name(parts[0])
    if name in RESERVED or len(parts) < 2 or parts[1] not in SQL_TYPE:
        raise SystemExit(f"{value}: expected FIELD:text:MAX, FIELD:i64 or FIELD:bool")
    kind = parts[1]
    if kind == "text" and len(parts) == 3 and parts[2].isdigit() and 1 <= int(parts[2]) <= 65536:
        return name, {"type": kind, "max": int(parts[2])}
    if kind != "text" and len(parts) == 2:
        return name, {"type": kind}
    raise SystemExit(f"{value}: invalid type or text byte limit")


def column(name, field, addition=False):
    if field["type"] == "text":
        constraint = f' CHECK(length(CAST("{name}" AS BLOB)) <= {field["max"]})'
        default = " DEFAULT ''" if addition else ""
    elif field["type"] == "bool":
        constraint = f' CHECK("{name}" IN (0,1))'
        default = " DEFAULT 0" if addition else ""
    else:
        constraint = ""
        default = " DEFAULT 0" if addition else ""
    return f'"{name}" {SQL_TYPE[field["type"]]} NOT NULL{default}{constraint}'


def write_crud(folder, name, arguments):
    name = require_name(name)
    fields = dict(parse_field(argument) for argument in arguments)
    if not fields or len(fields) != len(arguments) or len(fields) > 50:
        raise SystemExit("Specify one to 50 unique --field values.")
    destination = folder / "features" / name
    if destination.exists():
        raise SystemExit(f"{destination}: feature already exists")
    workspace = {"type": "text", "max": 40, "source": "path"}
    resource = {"type": "text", "max": 40, "source": "path"}
    path = {"workspace_id": workspace, "resource_id": resource}
    properties = {"workspace_id": {"type": "text", "max": 40},
                  "resource_id": {"type": "text", "max": 40}, **fields}
    updates = {key: {**field, "required": False} for key, field in fields.items()}
    csrf = {"csrf": {"type": "text", "max": 64}}
    declarations = {
        f"{name}_show_input": {"kind": "input", "fields": path},
        f"{name}_create_json": {"kind": "input", "fields": {"workspace_id": workspace,
                                                           "resource_id": properties["resource_id"], **fields}},
        f"{name}_create_form": {"kind": "input", "fields": {"workspace_id": workspace,
                                                           "resource_id": properties["resource_id"], **fields, **csrf}},
        f"{name}_update_json": {"kind": "input", "fields": {**path, **updates}},
        f"{name}_update_form": {"kind": "input", "fields": {**path, **updates, **csrf}},
        f"{name}_output": {"kind": "output", "fields": properties},
    }
    contracts = folder / "contracts.json"
    current = json.loads(contracts.read_text())
    if set(declarations) & set(current):
        raise SystemExit(f"{contracts}: conflicting contract name")
    model = {"table": name, "fields": fields}
    destination.mkdir(parents=True)
    (destination / "model.json").write_text(json.dumps(model, indent=2) + "\n")
    definitions = ['    workspace_id TEXT NOT NULL REFERENCES workspaces(slug)',
                   '    resource_id TEXT NOT NULL', '    author_id INTEGER NOT NULL REFERENCES users(id)']
    definitions += ["    " + column(key, field) for key, field in fields.items()]
    definitions += ["    PRIMARY KEY (workspace_id, resource_id)"]
    draft = f'-- Review authorization scope and durability before applying.\nCREATE TABLE "{name}" (\n'
    draft += ",\n".join(definitions) + "\n) STRICT;\n"
    (destination / "create.sql.draft").write_text(draft)
    existing = contracts.read_text().rstrip()
    additions = json.dumps(declarations, indent=2)[2:-2]
    closing = existing.rfind("}")
    contents = existing[:closing].rstrip()
    separator = "" if not current else ","
    updated = contracts.with_suffix(".json.new")
    updated.write_text(contents + separator + "\n" + additions + "\n}\n")
    updated.replace(contracts)
    print(f"Created contracts in {contracts.name} and drafts in {destination.relative_to(folder)}.")


def load_model(path):
    model = json.loads(path.read_text())
    table = require_name(model["table"])
    fields = {}
    for key, field in model["fields"].items():
        value = f"{key}:{field['type']}" + (f":{field.get('max', 0)}" if field["type"] == "text" else "")
        name, declaration = parse_field(value)
        fields[name] = declaration
    return table, fields


def diff_models(before, after):
    table, old = load_model(before)
    new_table, new = load_model(after)
    if table != new_table:
        raise SystemExit("Table rename requires a hand-written migration.")
    if any(new.get(key) != field for key, field in old.items()):
        raise SystemExit("Changes and removals require a hand-written migration.")
    print("-- Review defaults and add a backfill where required.")
    for key, field in new.items():
        if key not in old:
            print(f'ALTER TABLE "{table}" ADD COLUMN {column(key, field, True)};')
