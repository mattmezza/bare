#!/usr/bin/env python3
"""Build the pinned WebSocket framing library for the application target."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile

from dependencies import ROOT, install


def main():
    output = Path(sys.argv[1])
    compiler = sys.argv[2]
    lock = json.loads((ROOT / "third_party/versions.json").read_text())["wslay"]
    cache = ROOT / "build/downloads"
    install("wslay", lock, output, cache)
    source = output / "source"
    if source.exists():
        shutil.rmtree(source)
    with tarfile.open(cache / lock["sha256"]) as archive:
        archive.extractall(output, filter="data")
    (output / f"wslay-release-{lock['version']}").rename(source)
    with (ROOT / "third_party/wslay-compat.patch").open("rb") as contents:
        subprocess.run(["patch", "-p1"], cwd=source, stdin=contents, check=True)
    target = os.environ.get("BARE_EVENT_TARGET_ARCH")
    cross = [f"-DCMAKE_SYSTEM_PROCESSOR={target}", "-DCMAKE_SYSTEM_NAME=Linux"] if target else []
    build = output / "build"
    subprocess.run(["cmake", "-S", source, "-B", build, *cross,
                    f"-DCMAKE_C_COMPILER={compiler}", "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
                    "-DWSLAY_CONFIGURE_INSTALL=OFF", "-DWSLAY_STATIC=ON"], check=True)
    subprocess.run(["cmake", "--build", build, "--target", "wslay", "--parallel", "4"], check=True)
    # The upstream CMake project labels its generated header with a dev
    # version. Bare reports the version authenticated by its archive lock.
    (output / "version.h").write_text(f'#define BARE_WSLAY_VERSION "{lock["version"]}"\n')


if __name__ == "__main__":
    main()
