#!/usr/bin/env python3
"""Generate typed C binders and schemas from a flat JSON contract declaration."""
import argparse
import json
from pathlib import Path
import re

IDENTIFIER = re.compile(r"[a-z][a-z0-9_]*\Z")
TYPES = {"text": ("bare_str", "TEXT"), "i64": ("int64_t", "I64"), "bool": ("bool", "BOOL")}
SOURCES = {"path", "query", "body", "output"}


def fail(source, context, reason):
    raise SystemExit(f"{source}: {context}: {reason}")


def generate(source, display_source):
    try:
        declarations = json.loads(source.read_text())
    except (OSError, ValueError) as error:
        raise SystemExit(f"{source}: {error}") from error
    if not isinstance(declarations, dict) or not declarations:
        fail(source, "contracts", "expected a nonempty object")
    header = ["/* Generated. Edit the input declaration. */", "#ifndef APP_CONTRACTS_GENERATED_H",
              "#define APP_CONTRACTS_GENERATED_H", "#include \"bare_contract.h\"", ""]
    code = ["/* Generated. Edit the input declaration. */", "#include \"contracts.gen.h\"", ""]
    for name, declaration in declarations.items():
        if not IDENTIFIER.fullmatch(name) or not isinstance(declaration, dict):
            fail(source, name, "expected a C identifier and object")
        kind = declaration.get("kind")
        fields = declaration.get("fields")
        if kind not in {"input", "output"} or not isinstance(fields, dict) or len(fields) > 64:
            fail(source, name, "expected input or output kind and a field object")
        if set(declaration) != {"kind", "fields"}:
            fail(source, name, "unknown contract property")
        header.append("typedef struct {")
        if not fields:
            header.append("    unsigned char reserved;")
        if fields:
            code.append(f"static const bare_field {name}_fields[] = {{")
        for field, spec in fields.items():
            where = f"{name}.{field}"
            if not IDENTIFIER.fullmatch(field) or not isinstance(spec, dict):
                fail(source, where, "expected a C identifier and object")
            typ = spec.get("type")
            location = spec.get("source", "output" if kind == "output" else "body")
            required = spec.get("required", True)
            maximum = spec.get("max", 0)
            if typ not in TYPES or location not in SOURCES or (kind == "output") != (location == "output"):
                fail(source, where, "invalid field type or source")
            if set(spec) - {"type", "source", "required", "max"} or not isinstance(required, bool):
                fail(source, where, "invalid field property")
            if not required and (location == "path" or f"has_{field}" in fields):
                fail(source, where, "optional path or colliding presence field")
            if (typ == "text" and (type(maximum) is not int or not 1 <= maximum <= 65536)) or (
                typ != "text" and "max" in spec
            ):
                fail(source, where, "text fields require max between 1 and 65536")
            c_type, type_name = TYPES[typ]
            header.append(f"    {c_type} {field};")
            present = "SIZE_MAX"
            if not required:
                header.append(f"    bool has_{field};")
                present = f"offsetof({name}, has_{field})"
            code.extend([f'    {{.name = "{field}", .type = BARE_FIELD_{type_name},',
                         f"     .source = BARE_{location.upper()}_FIELD, .offset = offsetof({name}, {field}),",
                         f"     .presence_offset = {present}, .max_bytes = {maximum}}},"])
        if fields:
            code.append("};")
        header.extend([f"}} {name};", f"extern const bare_contract {name}_spec;"])
        code.extend([f"const bare_contract {name}_spec = {{",
                     f'    .name = "{name}", .source = {json.dumps(display_source + "#" + name)},',
                     f"    .size = sizeof({name}), .fields = {name + '_fields' if fields else 'NULL'},",
                     f"    .count = {len(fields)},", "};"])
        if kind == "input":
            signature = f"bare_status {name}_bind(bare_request *request, {name} *output)"
            header.append(signature + ";")
            code.extend([signature, "{", f"    return bare_bind(request, &{name}_spec, output);", "}"])
        header.append("")
        code.append("")
    header.append("#endif")
    return {"contracts.gen.h": "\n".join(header) + "\n", "contracts.gen.c": "\n".join(code)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--display-source", default="contracts.json")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    for name, content in generate(args.source, args.display_source).items():
        destination = args.output / name
        if args.check:
            if not destination.is_file() or destination.read_text() != content:
                raise SystemExit(f"{destination}: generated file is stale; rebuild the app")
        else:
            args.output.mkdir(parents=True, exist_ok=True)
            destination.write_text(content)


if __name__ == "__main__":
    main()
