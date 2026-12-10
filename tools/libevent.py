#!/usr/bin/env python3
"""Build the pinned libevent archive with bare's adapter patches."""
import argparse
import json
import os
import shutil
import subprocess
import tarfile
from pathlib import Path

from dependencies import ROOT, install


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("compiler")
    parser.add_argument("--tls", action="store_true")
    parser.add_argument("--jobs", default="4")
    args = parser.parse_args()
    source = args.output / "source"
    build = args.output / "build"
    lock = json.loads((ROOT / "third_party/versions.json").read_text())["libevent"]
    cache = ROOT / "build/downloads"
    install("libevent", lock, args.output, cache)
    if source.exists():
        shutil.rmtree(source)
    # The archive was authenticated against the pinned SHA-256 by install().
    with tarfile.open(cache / lock["sha256"]) as archive:
        archive.extractall(args.output, filter="data")
    (args.output / f"libevent-release-{lock['version']}").rename(source)
    patches = (
        "libevent-connection-hook.patch",
        "libevent-upgrade.patch",
        "libevent-request-policy.patch",
        "libevent-debug-mode-race.patch",
    )
    for patch in patches:
        with (ROOT / "third_party" / patch).open("rb") as contents:
            subprocess.run(["patch", "-p1"], cwd=source, stdin=contents, check=True)
    target = os.environ.get("BARE_EVENT_TARGET_ARCH")
    cross = [f"-DCMAKE_SYSTEM_PROCESSOR={target}", "-DCMAKE_SYSTEM_NAME=Linux"] if target else []
    subprocess.run(["cmake", "-S", source, "-B", build, *cross,
                    f"-DCMAKE_C_COMPILER={args.compiler}", "-DCMAKE_BUILD_TYPE=Release",
                    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5", "-DEVENT__LIBRARY_TYPE=STATIC", f"-DEVENT__DISABLE_OPENSSL={'OFF' if args.tls else 'ON'}",
                    "-DEVENT__DISABLE_TESTS=ON", "-DEVENT__DISABLE_REGRESS=ON",
                    "-DEVENT__DISABLE_SAMPLES=ON", "-DEVENT__DISABLE_BENCHMARK=ON",
                    "-DEVENT__DISABLE_THREAD_SUPPORT=ON", "-DEVENT__DISABLE_GCC_WARNINGS=ON"],
                   check=True)
    targets = ["event_static", "event_openssl_static"] if args.tls else ["event_static"]
    subprocess.run(["cmake", "--build", build, "--target", *targets, "--parallel", args.jobs],
                   check=True)


if __name__ == "__main__":
    main()
