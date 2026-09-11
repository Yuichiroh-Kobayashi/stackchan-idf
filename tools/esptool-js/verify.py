#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Verify an already downloaded release archive; optionally restore to a new file."""
import argparse
import hashlib
import json
from pathlib import Path
import tarfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("--output", type=Path, help="new output file; never overwrite")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    manifest = json.loads(Path(__file__).with_name("provenance.json").read_text())
    archive = args.archive.read_bytes()
    if hashlib.sha256(archive).hexdigest() != manifest["package_sha256"]:
        raise ValueError("archive SHA-256 mismatch; no output written")
    with tarfile.open(args.archive) as package:
        member = package.getmember(manifest["archive_member"])
        if not member.isfile() or member.size != manifest["bundle_bytes"]:
            raise ValueError("bundle member type/size mismatch")
        bundle = package.extractfile(member).read()
    if hashlib.sha256(bundle).hexdigest() != manifest["bundle_sha256"]:
        raise ValueError("bundle SHA-256 mismatch")
    if (root / manifest["tracked_destination"]).read_bytes() != bundle:
        raise ValueError("tracked bundle differs; do not overwrite it")
    if args.output:
        with args.output.open("xb") as output:
            output.write(bundle)
    print(f"PASS: official release bundle equals tracked file ({len(bundle)} bytes)")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError) as error:
        raise SystemExit(f"FAIL: {error}") from error
