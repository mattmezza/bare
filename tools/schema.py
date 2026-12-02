"""Create editable workspace resources and reviewable SQLite migration drafts."""
import json
from pathlib import Path
import re
from string import Template

NAME = re.compile(r"[a-z][a-z0-9_]{0,39}\Z")
SQL_TYPE = {"text": "TEXT", "i64": "INTEGER", "bool": "INTEGER"}
RESERVED = {"workspace_id", "resource_id", "author_id", "csrf"}
C_KEYWORDS = set("""auto bool break case char const continue default do double else enum extern
    false float for goto if inline int long register restrict return short signed sizeof static
    struct switch true typedef union unsigned void volatile while""".split())
SCAFFOLD = Path(__file__).parent / "scaffolds/crud"


def require_name(name):
    if not NAME.fullmatch(name):
        raise SystemExit(f"{name!r}: expected a lowercase identifier of up to 40 characters")
    return name


def parse_field(value):
    parts = value.split(":")
    name = require_name(parts[0])
    if name in RESERVED or name in C_KEYWORDS or name.startswith("has_"):
        raise SystemExit(f"{name}: reserved field name")
    if len(parts) < 2 or parts[1] not in SQL_TYPE:
        raise SystemExit(f"{value}: expected FIELD:text:MAX, FIELD:i64 or FIELD:bool")
    kind = parts[1]
    if kind == "text" and len(parts) == 3 and re.fullmatch(r"[0-9]{1,5}", parts[2]) and 1 <= int(parts[2]) <= 65536:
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


def generate_views(destination, name, title, fields):
    create, edit, output = [], [], []
    classes = 'class="rounded border border-slate-300 px-3 py-2"'
    for key, field in fields.items():
        label = key.replace("_", " ").capitalize()
        value = "{{field_" + key + "}}"
        initial = ""
        if field["type"] == "text":
            control = f'<textarea {classes} name="{key}" maxlength="{field["max"]}">\n{{}}</textarea>'
        elif field["type"] == "i64":
            control = f'<input {classes} type="number" step="1" name="{key}" value="{{}}" required>'
            initial = "0"
        else:
            control = (f'<select {classes} name="{key}">'
                       '<option value="false"{}>No</option><option value="true"{}>Yes</option></select>')
        if field["type"] == "bool":
            new_control = control.format("", "")
            edit_control = control.format("{{no_" + key + "}}", "{{yes_" + key + "}}")
        else:
            new_control, edit_control = control.format(initial), control.format(value)
        for inputs, markup in ((create, new_control), (edit, edit_control)):
            inputs.append(f'  <label class="grid gap-1 font-medium">{label}\n    {markup}\n  </label>')
        output.append(f'  <div><dt class="font-medium">{label}</dt><dd class="whitespace-pre-wrap">{value}</dd></div>')
    for view, content in (("list", []), ("next", []), ("create", create), ("edit", edit), ("show", output)):
        text = Template((SCAFFOLD / f"{view}.html.in").read_text()).substitute(
            name=name, title=title, inputs="\n".join(content), outputs="\n".join(content))
        (destination / f"{name}_{view}.html").write_text(text)


def generate_code(destination, name, fields):
    title = name.replace("_", " ").capitalize()
    quote = r'\"'
    columns = ",".join(f"{quote}{key}{quote}" for key in fields)
    reads, insert, update, assigns, copies, formats, html = [], [], [], [], [], [], []
    for i, (key, field) in enumerate(fields.items(), 1):
        member = f"item->record.{key}"
        value = f"item->changes.{key}"
        old = f"item->changes.has_{key} ? {value} : {member}"
        kind = field["type"]
        binding = "bare_text" if kind == "text" else "bare_i64"
        insert.append(f"        {binding}({value}),")
        update.append(f"        {binding}({old}),")
        assigns.append(f'{quote}{key}{quote}=?{i + 2}')
        copies.append(f"        .{key} = input.{key}, .has_{key} = true,")
        if kind == "text":
            reads += [f"    if (read_text(item->request, row, {i}, &{member}) != BARE_OK)",
                      "        return BARE_INTERNAL;"]
            html_value = member
        elif kind == "bool":
            reads.append(f"    {member} = bare_row_get(row, {i}).i64 != 0;")
            html_value = f'{member} ? BARE_STR("Yes") : BARE_STR("No")'
            html += [f'        FIELD("no_{key}", {member} ? BARE_STR("") : BARE_STR(" selected")),',
                     f'        FIELD("yes_{key}", {member} ? BARE_STR(" selected") : BARE_STR("")),']
        else:
            reads.append(f"    {member} = bare_row_get(row, {i}).i64;")
            formats.extend((f"    char formatted_{key}[24];",
                            f'    snprintf(formatted_{key}, sizeof(formatted_{key}), "%" PRId64, {member});'))
            html_value = f"app_string(formatted_{key})"
        html.append(f'        FIELD("field_{key}", {html_value}),')
    params = ",".join(f"?{i}" for i in range(1, len(fields) + 4))
    substitutions = dict(name=name, title=title, field_columns=columns, insert_parameters=params,
                         read_columns="\n".join(reads), insert_values="\n".join(insert),
                         update_values="\n".join(update), update_assignments=",".join(assigns),
                         from_form="\n".join(copies), format_fields="\n".join(formats),
                         html_fields="\n".join(html))
    for file in ("resource.c", "routes.inc"):
        template = Template((SCAFFOLD / (file + ".in")).read_text())
        (destination / file).write_text(template.substitute(substitutions))
    handlers = ["/* Editable route handlers. */", "#include \"bare.h\"", ""]
    for prefix, actions in (("api", ("list", "show", "create", "update", "delete")),
                            ("web", ("list", "show", "create", "update", "delete"))):
        if prefix == "web":
            handlers.append("#ifndef BARE_API_ONLY")
        handlers.extend(f"bare_response *{name}_{prefix}_{action}(bare_request *);" for action in actions)
    (destination / "handlers.h").write_text("\n".join(handlers + ["#endif", ""]))
    generate_views(destination, name, title, fields)

    example = {"text": "a", "i64": 1, "bool": True}
    changed = {"text": "<", "i64": 0, "bool": False}
    first = next(iter(fields))
    fixture = Template((SCAFFOLD / "test.py.in").read_text()).substitute(
        name=name, sample_values=repr({key: example[field["type"]] for key, field in fields.items()}),
        update_values=repr({first: changed[fields[first]["type"]]}))
    (destination / "test.py").write_text(fixture)


def write_crud(folder, name, arguments):
    name = require_name(name)
    if name.startswith("sqlite_"):
        raise SystemExit(f"{name}: reserved SQLite table prefix")
    fields = dict(parse_field(argument) for argument in arguments)
    if not fields or len(fields) != len(arguments) or len(fields) > 50:
        raise SystemExit("Specify one to 50 unique --field values.")
    if sum(field.get("max", 0) for field in fields.values()) > 65536:
        raise SystemExit("Declared text fields may total at most 64 KiB per record.")
    destination = folder / "features" / name
    if destination.exists():
        raise SystemExit(f"{destination}: feature already exists")
    slug = {"type": "text", "max": 40, "format": "slug"}
    workspace = {**slug, "source": "path"}
    path = {"workspace_id": workspace, "resource_id": workspace}
    summary = {"workspace_id": slug, "resource_id": slug}
    properties = {**summary, **fields}
    updates = {key: {**field, "required": False} for key, field in fields.items()}
    csrf = {"csrf": {"type": "text", "max": 64}}
    declarations = {
        f"{name}_list_input": {"kind": "input", "fields": {"workspace_id": workspace,
            "after": {**slug, "source": "query", "required": False},
            "limit": {"type": "i64", "min": 1, "max": 50, "source": "query", "required": False}}},
        f"{name}_show_input": {"kind": "input", "fields": path},
        f"{name}_create_json": {"kind": "input", "fields": {"workspace_id": workspace,
                                                           "resource_id": properties["resource_id"], **fields}},
        f"{name}_create_form": {"kind": "input", "fields": {"workspace_id": workspace,
                                                           "resource_id": properties["resource_id"], **fields, **csrf}},
        f"{name}_update_json": {"kind": "input", "fields": {**path, **updates}},
        f"{name}_update_form": {"kind": "input", "fields": {**path, **fields, **csrf}},
        f"{name}_delete_form": {"kind": "input", "fields": {**path, **csrf}},
        f"{name}_summary": {"kind": "output", "fields": summary},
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
    generate_code(destination, name, fields)
    existing = contracts.read_text().rstrip()
    additions = json.dumps(declarations, indent=2)[2:-2]
    closing = existing.rfind("}")
    contents = existing[:closing].rstrip()
    separator = "" if not current else ","
    updated = contracts.with_suffix(".json.new")
    updated.write_text(contents + separator + "\n" + additions + "\n}\n")
    updated.replace(contracts)
    print(f"Created editable routes, queries and views in features/{name} and declarations in contracts.json.")
    print(f"Review the policy in features/{name}/resource.c and promote create.sql.draft into migrations/.")
    print(f'Add #include "{name}/routes.inc" to features/routes.inc.')
    print("Run bare test and ./build/app migrate plan.")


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
