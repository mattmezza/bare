#!/usr/bin/env python3
"""Generate typed C binders and schemas from a JSON contract declaration."""
import argparse
import json
from pathlib import Path
import re

IDENTIFIER = re.compile(r"[a-z][a-z0-9_]*\Z")
FUNCTION = re.compile(r"[A-Za-z_][A-Za-z0-9_]*\Z")
TYPES = {"text": ("bare_str", "TEXT"), "i64": ("int64_t", "I64"), "bool": ("bool", "BOOL")}
LISTS = {"text": "bare_text_list", "i64": "bare_i64_list", "bool": "bare_bool_list"}
DEPTH = 8  # Objects and arrays, counting the root object; matches the runtime.
MAX_ITEMS = 1000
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


def field_rules(source, where, identifier, typ, spec, common, checks):
    allowed = {"text": {"min", "max", "nonblank", "format", "choices", "check"},
               "i64": {"min", "max", "check"}, "bool": set()}
    if set(spec) - common - allowed[typ]:
        fail(source, where, "unsupported rule for this field type")
    rules = []
    choices_code = []
    maximum = 0
    if typ == "text":
        minimum, maximum = spec.get("min", 0), spec.get("max")
        if (type(minimum) is not int or type(maximum) is not int or
                not 0 <= minimum <= maximum or not 1 <= maximum <= 1048576):
            fail(source, where, "text requires 0 <= min <= max, with max between 1 and 1048576")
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
    if "check" in spec:
        function = spec["check"]
        if not isinstance(function, str) or not FUNCTION.fullmatch(function):
            fail(source, where, "check must name a C function")
        if checks.setdefault(function, typ) != typ:
            fail(source, where, f"check {function} is used for both text and i64")
        rules.append(f".{typ}_check = {function}")
    if not rules:
        return maximum, [], "NULL"
    return (maximum, choices_code + [f"static const bare_rules {identifier}_rules = {{",
            *[f"    {item}," for item in rules], "};"], f"&{identifier}_rules")


def unknown_policy(source, where, spec, inherited, kind):
    if "unknown" not in spec:
        return inherited
    if kind == "output" or spec["unknown"] not in ("reject", "ignore"):
        fail(source, where, "unknown must be reject or ignore, in input contracts")
    return spec["unknown"] == "ignore"


class Generator:
    def __init__(self, source, display_source):
        self.source = source
        self.display_source = display_source
        self.header = []
        self.code = []
        self.checks = {}
        self.types = set()

    def fail(self, where, reason):
        fail(self.source, where, reason)

    def type_name(self, name, where):
        if name in self.types:
            self.fail(where, f"generated type {name} collides with another name")
        self.types.add(name)
        return name

    def emit_struct(self, name, fields, kind, where, path, ignore, depth):
        """Append the typedef, descriptors and contract for one object.
        Nested objects are emitted first; path is None at the top level."""
        nested = path is not None
        if not isinstance(fields, dict) or len(fields) > 64:
            self.fail(where, "expected an object of at most 64 fields")
        members, descriptors = [], []
        for field, spec in fields.items():
            at = f"{where}.{field}"
            if not IDENTIFIER.fullmatch(field) or not isinstance(spec, dict):
                self.fail(at, "expected a C identifier and object")
            typ = spec.get("type")
            default = "output" if kind == "output" else "body"
            location = default if nested else spec.get("source", default)
            required = spec.get("required", True)
            nullable = spec.get("nullable", False)
            common = {"type", "required", "nullable"} | (set() if nested else {"source"})
            if (not isinstance(typ, str) or typ not in (*TYPES, "object", "array") or
                    not isinstance(location, str) or location not in SOURCES or
                    (kind == "output") != (location == "output")):
                self.fail(at, "invalid field type or source")
            if not isinstance(required, bool):
                self.fail(at, "required must be a boolean")
            if not required and (location == "path" or f"has_{field}" in fields):
                self.fail(at, "optional path or colliding presence field")
            if not isinstance(nullable, bool):
                self.fail(at, "nullable must be a boolean")
            if nullable and (location not in ("body", "output") or f"{field}_null" in fields):
                self.fail(at, "nullable needs a body or output field without a colliding null flag")
            identifier = f"{name}_{field}"
            report = field if not nested else f"{path}.{field}"
            extras, rule_code, rule_pointer, maximum = [], [], "NULL", 0
            if typ == "object":
                if location not in ("body", "output"):
                    self.fail(at, "objects are body or output fields")
                if set(spec) - common - {"fields", "unknown"}:
                    self.fail(at, "unsupported rule for this field type")
                if depth + 1 > DEPTH:
                    self.fail(at, f"objects and arrays nest at most {DEPTH} levels")
                c_type = self.type_name(identifier, at)
                self.emit_struct(c_type, spec.get("fields"), kind, at, report,
                                 unknown_policy(self.source, at, spec, ignore, kind), depth + 1)
                type_name = "OBJECT"
                extras.append(f".object = &{c_type}_spec")
            elif typ == "array":
                if location == "path":
                    self.fail(at, "arrays are query, body or output fields")
                if set(spec) - common - {"items", "min_items", "max_items"}:
                    self.fail(at, "unsupported rule for this field type")
                least, most = spec.get("min_items", 0), spec.get("max_items")
                if (type(least) is not int or type(most) is not int or
                        not 0 <= least <= most or not 1 <= most <= MAX_ITEMS):
                    self.fail(at, f"arrays require 0 <= min_items <= max_items, with max_items between 1 and {MAX_ITEMS}")
                items = spec.get("items")
                item_type = items.get("type") if isinstance(items, dict) else None
                if not isinstance(item_type, str) or item_type not in (*TYPES, "object"):
                    self.fail(at, "items must be a text, i64, bool or object declaration")
                if depth + 1 > DEPTH or (item_type == "object" and depth + 2 > DEPTH):
                    self.fail(at, f"objects and arrays nest at most {DEPTH} levels")
                if item_type == "object":
                    if location == "query":
                        self.fail(at, "query arrays hold text, i64 or bool items")
                    if set(items) - {"type", "fields", "unknown"}:
                        self.fail(at, "unsupported rule for object items")
                    item = self.type_name(f"{identifier}_item", at)
                    c_type = self.type_name(f"{identifier}_list", at)
                    self.emit_struct(item, items.get("fields"), kind, f"{at}.items", f"{report}[]",
                                     unknown_policy(self.source, at, items, ignore, kind), depth + 2)
                    self.header.extend(["typedef struct {", f"    const {item} *items;", "    size_t count;",
                                        f"}} {c_type};", ""])
                    extras.extend([".item_type = BARE_FIELD_OBJECT", f".object = &{item}_spec"])
                else:
                    maximum, rule_code, rule_pointer = field_rules(self.source, f"{at}.items", identifier,
                                                                   item_type, items, {"type"}, self.checks)
                    c_type = LISTS[item_type]
                    extras.append(f".item_type = BARE_FIELD_{TYPES[item_type][1]}")
                type_name = "ARRAY"
                extras.append((f".min_items = {least}, " if least else "") + f".max_items = {most}")
            else:
                maximum, rule_code, rule_pointer = field_rules(self.source, at, identifier, typ, spec,
                                                               common, self.checks)
                c_type, type_name = TYPES[typ]
            self.code.extend(rule_code)
            members.append(f"    {c_type} {field};")
            present = "SIZE_MAX"
            if not required:
                members.append(f"    bool has_{field};")
                present = f"offsetof({name}, has_{field})"
            if nullable:
                members.append(f"    bool {field}_null;")
                extras.append(f".nullable = true, .null_offset = offsetof({name}, {field}_null)")
            if nested:
                extras.append(f".path = {c_string(report)}")
            last = f"     .presence_offset = {present}, .max_bytes = {maximum}, .rules = {rule_pointer}"
            descriptors.extend([f'    {{.name = "{field}", .type = BARE_FIELD_{type_name},',
                                f"     .source = BARE_{location.upper()}_FIELD, .offset = offsetof({name}, {field}),"])
            if extras:
                descriptors.extend([last + ",", f"     {', '.join(extras)}}},"])
            else:
                descriptors.append(last + "},")
        self.header.append("typedef struct {")
        self.header.extend(members or ["    unsigned char reserved;"])
        self.header.append(f"}} {name};")
        if fields:
            self.code.extend([f"static const bare_field {name}_fields[] = {{", *descriptors, "};"])
        self.code.extend([f"{'static ' if nested else ''}const bare_contract {name}_spec = {{",
                          f'    .name = "{name}", .source = {c_string(self.display_source + "#" + where)},',
                          f"    .size = sizeof({name}), .fields = {name + '_fields' if fields else 'NULL'},",
                          f"    .count = {len(fields)},", *(["    .ignore_unknown = true,"] if ignore else []),
                          "};"])
        if nested:
            self.header.append("")


def generate(source, display_source):
    try:
        declarations = json.loads(source.read_text(encoding="utf-8"), object_pairs_hook=unique_fields)
    except (OSError, ValueError) as error:
        raise SystemExit(f"{source}: {error}") from error
    if not isinstance(declarations, dict) or not declarations:
        fail(source, "contracts", "expected a nonempty object")
    generator = Generator(source, display_source)
    header, code = generator.header, generator.code
    header.extend(["/* Generated. Edit the input declaration. */", "#ifndef APP_CONTRACTS_GENERATED_H",
                   "#define APP_CONTRACTS_GENERATED_H", "#include \"bare_contract.h\"", ""])
    code.extend(["/* Generated. Edit the input declaration. */", "#include \"contracts.gen.h\"", ""])
    for name, declaration in declarations.items():
        if not IDENTIFIER.fullmatch(name) or not isinstance(declaration, dict):
            fail(source, name, "expected a C identifier and object")
        generator.type_name(name, name)
    for name, declaration in declarations.items():
        kind = declaration.get("kind")
        fields = declaration.get("fields")
        if kind not in ("input", "output") or not isinstance(fields, dict) or len(fields) > 64:
            fail(source, name, "expected input or output kind and a field object")
        if set(declaration) - {"unknown"} != {"kind", "fields"}:
            fail(source, name, "unknown contract property")
        ignore = unknown_policy(source, name, declaration, False, kind)
        generator.emit_struct(name, fields, kind, name, None, ignore, 1)
        header.append(f"extern const bare_contract {name}_spec;")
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
    if generator.checks:
        parameter = {"text": "bare_str", "i64": "int64_t"}
        header[5:5] = [f"bool {function}({parameter[typ]} value);"
                       for function, typ in generator.checks.items()] + [""]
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
