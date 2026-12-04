#!/usr/bin/env python3
"""Zip an app folder for homebrew distribution.

Usage: bundle.py <app_dir> <out_zip>
Produces <out_zip> whose top-level entry is the app folder (e.g. PCC/...), the
layout a user extracts straight into /data/homebrew/. Prints the SHA-256 so it
can go in a store catalog record. Uses only the stdlib (no `zip` binary needed).
"""
import hashlib
import os
import sys
import zipfile


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: bundle.py <app_dir> <out_zip>")
    app_dir = os.path.normpath(sys.argv[1])   # e.g. dist/PCC
    out_zip = sys.argv[2]                      # e.g. dist/PCC-1.0.0.zip
    parent = os.path.dirname(app_dir)          # so arcnames start with PCC/

    if os.path.exists(out_zip):
        os.remove(out_zip)

    with zipfile.ZipFile(out_zip, "w", zipfile.ZIP_DEFLATED) as z:
        for dirpath, _dirs, files in os.walk(app_dir):
            for name in sorted(files):
                full = os.path.join(dirpath, name)
                arc = os.path.relpath(full, parent)
                z.write(full, arc)

    with open(out_zip, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    print("sha256: " + digest)


if __name__ == "__main__":
    main()
