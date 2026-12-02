#!/usr/bin/env python3
"""Generate typed C binders and schemas from a flat JSON contract declaration."""
import argparse
import json
from pathlib import Path
import re

IDENTIFIER = re.compile(r"[a-z][a-z0-9_]*\Z")
TYPES = {"text": ("bare_str", "TEXT"), "i64": ("int64_t", "I64"), "bool": ("bool", "BOOL")}
SOURCES = {"path", "query", "body", "output"}
INT64_MIN = -(2 ** 63)
INT64_MAX = 2 ** 63 - 1


def fail(source, context, reason):
    raise SystemExit(f"{source}: {context}: {reason}")


def unique_fields(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate object key {key!r}")
        result[key] = value
    return result


def c_string(value):
    def escape(byte):
        if byte in (34, 92):
            return "\\" + chr(byte)
        if 32 <= byte < 127:
            return chr(byte)
        return f"\\{byte:03o}"

    return '"' + "".join(escape(byte) for byte in value.encode("utf-8")) + '"'


def integer_literal(value):
    if value == INT64_MIN:
        return "INT64_MIN"
    return str(value)


def field_rules(source, where, identifier, typ, spec):
    common = {"type", "source", "required"}
    allowed = {"text": {"min", "max", "nonblank", "format", "choices"},
               "i64": {"min", "max"}, "bool": set()}
    if set(spec) - common - allowed[typ]:
        fail(source, where, "unsupported rule for this field type")
    rules = []
    choices_code = []
    maximum = 0
    if typ == "text":
        minimum, maximum = spec.get("min", 0), spec.get("max")
        if (type(minimum) is not int or type(maximum) is not int or
                not 0 <= minimum <= maximum or not 1 <= maximum <= 65536):
            fail(source, where, "text requires 0 <= min <= max, with max between 1 and 65536")
        if minimum:
            rules.append(f".min_bytes = {minimum}")
        nonblank = spec.get("nonblank", False)
        if type(nonblank) is not bool:
            fail(source, where, "nonblank must be a boolean")
        if nonblank:
            rules.append(".nonblank = true")
        if "format" in spec:
            form = spec["format"]
            if form not in ("slug", "email"):
                fail(source, where, "format must be slug or email")
            rules.append(f".format = BARE_TEXT_{form.upper()}")
        if "choices" in spec:
            choices = spec["choices"]
            if (not isinstance(choices, list) or not 1 <= len(choices) <= 32 or
                    any(not isinstance(choice, str) or "\0" in choice for choice in choices) or
                    len(set(choices)) != len(choices)):
                fail(source, where, "choices must contain 1 to 32 unique UTF-8 strings")
            try:
                literals = [c_string(choice) for choice in choices]
                if any(not minimum <= len(choice.encode("utf-8")) <= maximum
                       for choice in choices):
                    fail(source, where, "choice exceeds the declared byte range")
            except UnicodeError:
                fail(source, where, "choices must contain valid UTF-8")
            choices_code = [f"static const char *const {identifier}_choices[] = {{",
                            *[f"    {literal}," for literal in literals], "};"]
            rules.extend([f".choices = {identifier}_choices", f".choice_count = {len(choices)}"])
    elif typ == "i64":
        bounds = [spec[key] for key in ("min", "max") if key in spec]
        if any(type(bound) is not int or not INT64_MIN <= bound <= INT64_MAX for bound in bounds):
            fail(source, where, "integer limits must fit signed 64-bit values")
        if len(bounds) == 2 and bounds[0] > bounds[1]:
            fail(source, where, "minimum exceeds maximum")
        for key, member in (("min", "minimum"), ("max", "maximum")):
            if key in spec:
                rules.extend([f".has_{member} = true", f".{member} = {integer_literal(spec[key])}"])
    if not rules:
        return maximum, [], "NULL"
    return (maximum, choices_code + [f"static const bare_rules {identifier}_rules = {{",
            *[f"    {item}," for item in rules], "};"], f"&{identifier}_rules")


def generate(source, display_source):
    try:
        declarations = json.loads(source.read_text(encoding="utf-8"), object_pairs_hook=unique_fields)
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
        if kind not in ("input", "output") or not isinstance(fields, dict) or len(fields) > 64:
            fail(source, name, "expected input or output kind and a field object")
        if set(declaration) != {"kind", "fields"}:
            fail(source, name, "unknown contract property")
        header.append("typedef struct {")
        if not fields:
            header.append("    unsigned char reserved;")
        descriptors = []
        for field, spec in fields.items():
            where = f"{name}.{field}"
            if not IDENTIFIER.fullmatch(field) or not isinstance(spec, dict):
                fail(source, where, "expected a C identifier and object")
            typ = spec.get("type")
            location = spec.get("source", "output" if kind == "output" else "body")
            required = spec.get("required", True)
            if (not isinstance(typ, str) or typ not in TYPES or
                    not isinstance(location, str) or location not in SOURCES or
                    (kind == "output") != (location == "output")):
                fail(source, where, "invalid field type or source")
            if not isinstance(required, bool):
                fail(source, where, "required must be a boolean")
            if not required and (location == "path" or f"has_{field}" in fields):
                fail(source, where, "optional path or colliding presence field")
            maximum, rule_code, rule_pointer = field_rules(source, where, f"{name}_{field}", typ, spec)
            code.extend(rule_code)
            c_type, type_name = TYPES[typ]
            header.append(f"    {c_type} {field};")
            present = "SIZE_MAX"
            if not required:
                header.append(f"    bool has_{field};")
                present = f"offsetof({name}, has_{field})"
            descriptors.extend([f'    {{.name = "{field}", .type = BARE_FIELD_{type_name},',
                                f"     .source = BARE_{location.upper()}_FIELD, .offset = offsetof({name}, {field}),",
                                f"     .presence_offset = {present}, .max_bytes = {maximum}, .rules = {rule_pointer}}},"])
        if fields:
            code.extend([f"static const bare_field {name}_fields[] = {{", *descriptors, "};"])
        header.extend([f"}} {name};", f"extern const bare_contract {name}_spec;"])
        code.extend([f"const bare_contract {name}_spec = {{",
                     f'    .name = "{name}", .source = {c_string(display_source + "#" + name)},',
                     f"    .size = sizeof({name}), .fields = {name + '_fields' if fields else 'NULL'},",
                     f"    .count = {len(fields)},", "};"])
        if kind == "input":
            bind = f"bare_status {name}_bind(bare_request *request, {name} *output)"
            checked = (f"bare_status {name}_bind_checked(bare_request *request, {name} *output, "
                       "bare_validation *errors)")
            validate = f"bare_status {name}_validate(const {name} *input, bare_validation *errors)"
            for signature, call in (
                (bind, f"bare_bind(request, &{name}_spec, output)"),
                (checked, f"bare_bind_checked(request, &{name}_spec, output, errors)"),
                (validate, f"bare_validate(&{name}_spec, input, errors)"),
            ):
                header.append(signature + ";")
                code.extend([signature, "{", f"    return {call};", "}"])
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
