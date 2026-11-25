#!/usr/bin/env python3
"""Hash a machine root's state exactly the way curlsim does.

State = every regular file except lut/, tpl/ (microcode), frames/ (output),
control/ (operator switches),
status/ and run/ (observer and driver bookkeeping). Serialisation: sorted
paths, each as  path NUL decimal-length NUL content.

    statehash.py ROOT            print the hash
    statehash.py --diff A B      list files that differ between two roots
"""
import hashlib
import os
import sys

SKIP = ("lut", "tpl", "frames", "status", "run", "control")


def state_files(root):
    out = {}
    for d, dirs, names in os.walk(root):
        rel = os.path.relpath(d, root)
        if rel == ".":
            dirs[:] = [x for x in dirs if x not in SKIP]
            names = [n for n in names if n not in SKIP]
        for n in names:
            p = os.path.join(d, n)
            if os.path.islink(p) or not os.path.isfile(p):
                continue
            key = os.path.relpath(p, root)
            with open(p, "rb") as f:
                out[key] = f.read()
    return out


def digest(files):
    h = hashlib.sha256()
    for k in sorted(files, key=lambda s: s.encode()):
        c = files[k]
        h.update(k.encode() + b"\0" + str(len(c)).encode() + b"\0" + c)
    return h.hexdigest()


def main(argv):
    if argv[:1] == ["--diff"]:
        a, b = state_files(argv[1]), state_files(argv[2])
        bad = 0
        for k in sorted(set(a) | set(b)):
            if a.get(k) != b.get(k):
                bad += 1
                if bad <= 40:
                    print(f"{k}: {a.get(k)!r} vs {b.get(k)!r}")
        print(f"{bad} files differ")
        return 1 if bad else 0
    print(digest(state_files(argv[0])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
