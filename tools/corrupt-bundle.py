#!/usr/bin/env python3
"""Negative test helper: copy a bundle with one table entry changed.

    corrupt-bundle.py IN OUT PATH NEWCONTENT

Writes OUT and OUT.sha256 (the corrupted bundle's own hash), so a run that
trusts OUT.sha256 loads it and lockstep must catch the wrong result."""
import hashlib
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "gen"))
import gen  # noqa: E402

src, dst, path, new = sys.argv[1:5]
files = gen.parse_bundle(open(src, "rb").read())
if path not in files:
    raise SystemExit(f"{path} not in bundle")
files[path] = new
data = gen.serialize(files)
open(dst, "wb").write(data)
open(dst + ".sha256", "w").write(hashlib.sha256(data).hexdigest() + "\n")
print(f"{path}: now {new!r}")
