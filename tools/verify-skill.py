#!/usr/bin/env python3
"""Verify local links and version parity for the bundled bare skill."""
from pathlib import Path
import re
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
version = re.search(r'#define BARE_VERSION "([^"]+)"', (root / "include/bare.h").read_text())[1]
skill = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "skills/bare"
entry = (skill / "SKILL.md").read_text()
assert f"Framework version `{version}`." in entry
assert subprocess.check_output([root / "tools/bare.py", "--version"], text=True).strip() == f"bare {version}"
for source in skill.rglob("*.md"):
    for link in re.findall(r"\]\(([^)#]+)(?:#[^)]+)?\)", source.read_text()):
        if "://" in link:
            continue
        assert (source.parent / link).exists(), f"{source}: missing link {link}"
print(f"Skill {version}: links and version parity pass")
