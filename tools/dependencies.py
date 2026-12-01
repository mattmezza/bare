#!/usr/bin/env python3
"""Download checksum-verified dependencies and copy only the selected files."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import tarfile
import tempfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def install(name, entry, output, cache):
    output.mkdir(parents=True, exist_ok=True)
    fingerprint = entry["sha256"]
    stamp = output / ".sha256"
    archive = cache / fingerprint
    if archive.is_file() and stamp.exists() and stamp.read_text() == fingerprint and all(
        (output / filename).is_file() for filename in entry["files"]
    ):
        stamp.touch()
        return
    if archive.exists():
        data = archive.read_bytes()
    else:
        with urllib.request.urlopen(entry["url"], timeout=60) as response:
            data = response.read(32 * 1024 * 1024 + 1)
    if hashlib.sha256(data).hexdigest() != fingerprint:
        raise SystemExit(f"{name}: dependency SHA-256 mismatch")
    if not archive.exists():
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=cache, delete=False) as temporary:
            temporary.write(data)
        Path(temporary.name).replace(archive)
    if data.startswith(b"PK"):
        with zipfile.ZipFile(io.BytesIO(data)) as source:
            for filename, member in entry["files"].items():
                (output / filename).write_bytes(source.read(member))
    else:
        with tarfile.open(fileobj=io.BytesIO(data)) as source:
            for filename, member in entry["files"].items():
                (output / filename).write_bytes(source.extractfile(member).read())
    stamp.write_text(fingerprint)


def main():
    entries = json.loads((ROOT / "third_party/versions.json").read_text())
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dependency", choices=entries)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cache", type=Path, default=ROOT / "build/downloads")
    args = parser.parse_args()
    install(args.dependency, entries[args.dependency], args.output, args.cache)


if __name__ == "__main__":
    main()
