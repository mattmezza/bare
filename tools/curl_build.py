#!/usr/bin/env python3
"""Build the pinned OpenSSL libcurl adapter dependency."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tarfile

from dependencies import ROOT, install

DISABLED_PROTOCOLS = [
    "DICT", "FILE", "FTP", "GOPHER", "IMAP", "LDAP", "LDAPS", "MQTT",
    "POP3", "RTSP", "TELNET", "TFTP", "WEBSOCKETS", "IPFS", "DOH",
]
DISABLED_FEATURES = ["ALTSVC", "COOKIES", "HSTS", "NETRC", "PROXY"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("compiler")
    args = parser.parse_args()
    lock = json.loads((ROOT / "third_party/versions.json").read_text())["curl"]
    cache = ROOT / "build/downloads"
    install("curl", lock, args.output, cache)
    source = args.output / "source"
    if source.exists():
        shutil.rmtree(source)
    with tarfile.open(cache / lock["sha256"]) as archive:
        archive.extractall(args.output, filter="data")
    (args.output / f"curl-{lock['version']}").rename(source)
    build = args.output / "build"
    defines = {
        "CMAKE_C_COMPILER": args.compiler, "CMAKE_BUILD_TYPE": "Release",
        "BUILD_CURL_EXE": "OFF", "BUILD_SHARED_LIBS": "OFF", "BUILD_STATIC_LIBS": "ON",
        "BUILD_TESTING": "OFF", "BUILD_EXAMPLES": "OFF", "BUILD_LIBCURL_DOCS": "OFF",
        "BUILD_MISC_DOCS": "OFF", "CURL_USE_OPENSSL": "ON", "CURL_DISABLE_OPENSSL_AUTO_LOAD_CONFIG": "ON",
        "CURL_ZLIB": "OFF", "CURL_ZSTD": "OFF", "CURL_BROTLI": "OFF", "USE_LIBIDN2": "OFF",
        "CURL_USE_LIBPSL": "OFF", "CURL_USE_LIBSSH2": "OFF", "USE_NGHTTP2": "OFF",
        "CURL_CA_PATH": "none", "CURL_CA_BUNDLE": "/etc/ssl/certs/ca-certificates.crt",
    }
    defines.update({f"CURL_DISABLE_{feature}": "ON" for feature in DISABLED_PROTOCOLS + DISABLED_FEATURES})
    subprocess.run(["cmake", "-S", source, "-B", build, *(f"-D{k}={v}" for k, v in defines.items())],
                   check=True)
    subprocess.run(["cmake", "--build", build, "--target", "libcurl_static", "--parallel", "4"], check=True)


if __name__ == "__main__":
    main()
