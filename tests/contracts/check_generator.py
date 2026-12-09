#!/usr/bin/env python3
"""Check that the contract generator rejects unsupported nested declarations."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

GENERATOR = Path(__file__).resolve().parents[2] / "tools" / "contracts.py"


def run(declarations, folder):
    source = Path(folder) / "contracts.json"
    source.write_text(json.dumps(declarations))
    return subprocess.run([sys.executable, str(GENERATOR), str(source), str(Path(folder) / "out")],
                          capture_output=True, text=True)


def field(spec, kind="input"):
    return {"sample": {"kind": kind, "fields": {"value": spec}}}


def nested(levels):
    spec = {"type": "bool"}
    for _ in range(levels):
        spec = {"type": "object", "fields": {"inner": spec}}
    return field(spec)


TEXT = {"type": "text", "max": 8}
REJECTED = {
    "max_items is required": field({"type": "array", "items": TEXT}),
    "max_items is bounded": field({"type": "array", "max_items": 1001, "items": TEXT}),
    "min_items fits max_items": field({"type": "array", "min_items": 3, "max_items": 2, "items": TEXT}),
    "items cannot be arrays": field({"type": "array", "max_items": 2,
                                     "items": {"type": "array", "max_items": 2, "items": TEXT}}),
    "items cannot be nullable": field({"type": "array", "max_items": 2, "items": {**TEXT, "nullable": True}}),
    "query arrays hold scalars": field({"type": "array", "source": "query", "max_items": 2,
                                        "items": {"type": "object", "fields": {}}}),
    "path arrays": field({"type": "array", "source": "path", "max_items": 2, "items": TEXT}),
    "query objects": field({"type": "object", "source": "query", "fields": {}}),
    "nullable query": field({**TEXT, "source": "query", "nullable": True}),
    "nested source": field({"type": "object", "fields": {"inner": {**TEXT, "source": "query"}}}),
    "unknown policy value": field({"type": "object", "unknown": "allow", "fields": {}}),
    "unknown on output": field({"type": "object", "unknown": "ignore", "fields": {}}, "output"),
    "check name": field({**TEXT, "check": "not a name"}),
    "check on bool": field({"type": "bool", "check": "flag"}),
    "nesting depth": nested(8),
    "null flag collision": {"sample": {"kind": "input", "fields": {
        "value": {**TEXT, "nullable": True}, "value_null": {"type": "bool"}}}},
    "check type conflict": {"sample": {"kind": "input", "fields": {
        "a": {**TEXT, "check": "same"}, "b": {"type": "i64", "check": "same"}}}},
    "nested type collision": {"sample": {"kind": "input", "fields": {"value": {"type": "object", "fields": {}}}},
                              "sample_value": {"kind": "input", "fields": {}}},
}

with tempfile.TemporaryDirectory() as folder:
    assert run(nested(7), folder).returncode == 0, "seven nested objects fit eight levels"
    for reason, declarations in REJECTED.items():
        result = run(declarations, folder)
        assert result.returncode and "contracts.json: sample" in result.stderr, (reason, result.stderr)
print("contract generator checks pass")
