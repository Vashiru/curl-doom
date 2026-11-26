#!/usr/bin/env python3
"""Template fuzzing: every step template, real curl vs the simulator.

For each instruction kind, build small random machine states (random
registers, a random encoding of that kind at a random pc, the memory words
it touches, random words where the next instruction is fetched), run ONE
step with real curl and one with curlsim, and compare every resulting file.
Some cases are built to fault (misaligned access, store to the WAD, illegal
instruction next); then both must refuse to run the step.

    fuzz.py WORKDIR [--per-kind N] [--seed S] [--jobs J]

WORKDIR/shared/{lut,tpl} must hold the unpacked microcode (gen.py --tree).
The curl under test is $CURL (default: curl on PATH).
"""
import argparse
import concurrent.futures as cf
import os
import random
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
CURL = os.environ.get("CURL", "curl")  # the curl that runs the machine
sys.path.insert(0, os.path.join(ROOT, "gen"))
import gen  # noqa: E402
from memmap import FB_BASE, FB_BYTES, IO_BASE, IO_BYTES, mempath  # noqa: E402

M32 = 0xffffffff
SPECIAL = [0, 1, 2, 0x7fffffff, 0x80000000, 0xffffffff, 0xfffffffe, 0x7f, 0x80, 0xff, 0x100, 0xffff, 0x10000]

R_ENC = {v: k for k, v in gen.R_KINDS.items()}
I_ENC = {v: k for k, v in gen.I_KINDS.items()}
L_ENC = {v: k for k, v in gen.LOADS.items()}
S_ENC = {v: k for k, v in gen.STORES.items()}
B_ENC = {v: k for k, v in gen.BRANCHES.items()}


def sx(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v >> (bits - 1) else v


def encode(kind, rnd):
    w = rnd.getrandbits(32)
    def setf(w, op, f3=None, f7=None):
        w = (w & ~0x7f) | op
        if f3 is not None:
            w = (w & ~(7 << 12)) | (f3 << 12)
        if f7 is not None:
            w = (w & ~(0x7f << 25)) | (f7 << 25)
        return w & M32
    if kind in R_ENC:
        f3, f7 = R_ENC[kind]
        return setf(w, 0x33, f3, f7)
    if kind in I_ENC:
        return setf(w, 0x13, I_ENC[kind])
    if kind == "slli":
        return setf(w, 0x13, 1, 0)
    if kind == "srli":
        return setf(w, 0x13, 5, 0)
    if kind == "srai":
        return setf(w, 0x13, 5, 0x20)
    if kind in L_ENC:
        return setf(w, 0x03, L_ENC[kind])
    if kind in S_ENC:
        return setf(w, 0x23, S_ENC[kind])
    if kind in B_ENC:
        return setf(w, 0x63, B_ENC[kind])
    return {"lui": setf(w, 0x37), "auipc": setf(w, 0x17), "jal": setf(w, 0x6f),
            "jalr": setf(w, 0x67, 0), "fence": setf(w, 0x0f, 0),
            "ecall": 0x00000073, "ebreak": 0x00100073}[kind]


def fields(w):
    return dict(rd=(w >> 7) & 31, rs1=(w >> 15) & 31, rs2=(w >> 20) & 31,
                imm_i=sx(w >> 20, 12), imm_s=sx(((w >> 25) << 5) | ((w >> 7) & 31), 12),
                imm_b=sx(((w >> 31) << 12) | (((w >> 7) & 1) << 11) | (((w >> 25) & 63) << 5) | (((w >> 8) & 15) << 1), 13),
                imm_j=sx(((w >> 31) << 20) | (((w >> 12) & 255) << 12) | (((w >> 20) & 1) << 11) | (((w >> 21) & 1023) << 1), 21))


def rand_word(rnd):
    if rnd.random() < 0.3:
        return rnd.choice(SPECIAL)
    return rnd.getrandbits(32)


def next_word(rnd):
    """What sits where the next instruction is fetched: usually a valid
    instruction of a random kind, sometimes anything."""
    if rnd.random() < 0.75:
        return encode(rnd.choice(gen.KINDS), rnd)
    return rnd.getrandbits(32)


def make_case(kind, rnd, fault):
    """Returns (files dict, expect_fault)."""
    pc = 0x80000000 + rnd.randrange(0, 0x10000, 4)
    w = encode(kind, rnd)
    # RV32I without C: jump/branch targets must be 4-aligned (imm bit 1 = 0)
    if kind in B_ENC:
        w &= ~(1 << 8)
    if kind == "jal":
        w &= ~(1 << 21)
    f = fields(w)
    regs = [0] + [rand_word(rnd) for _ in range(31)]
    mem = {pc: w}
    expect_fault = False
    size = {"lb": 1, "lbu": 1, "sb": 1, "lh": 2, "lhu": 2, "sh": 2, "lw": 4, "sw": 4}.get(kind)
    if size:
        if f["rs1"] == 0:  # x0 base would address near 0; pick another register
            w = (w & ~(31 << 15)) | (rnd.randrange(1, 32) << 15)
            mem[pc] = w
            f = fields(w)
        imm = f["imm_i"] if kind.startswith("l") else f["imm_s"]
        regions = [(0x80000000, 0x10000), (IO_BASE, IO_BYTES)]
        if kind.startswith("l"):
            regions.append((0x40000000, 0x10000))
        base, span = rnd.choice(regions)
        ea = base + rnd.randrange(0, span, size)
        if fault:
            choice = rnd.randrange(2)
            if choice == 0 and size > 1:
                ea += rnd.randrange(1, size)        # misaligned
            elif kind.startswith("s"):
                ea = 0x40000000 + rnd.randrange(0, 0x10000, 4)  # store into the WAD
            else:
                ea = 0x20000000 + rnd.randrange(0, 0x10000, 4)  # unmapped region
            expect_fault = True
        regs[f["rs1"]] = (ea - imm) & M32
        if f["rs2"] == f["rs1"] and kind.startswith("s"):
            pass  # the stored value is then the base, which is fine
        mem.setdefault(ea & ~3, rand_word(rnd))
    if kind == "jalr":
        if f["rs1"] == 0:
            w = (w & ~(31 << 15)) | (rnd.randrange(1, 32) << 15)
            mem[pc] = w
            f = fields(w)
        tgt = 0x80000000 + rnd.randrange(0, 0x10000, 4)
        if fault:
            tgt += 2
            expect_fault = True
        regs[f["rs1"]] = (tgt - f["imm_i"] + rnd.randrange(2)) & M32
        mem.setdefault(tgt & ~3, next_word(rnd))
    if kind == "jal":
        mem.setdefault((pc + f["imm_j"]) & M32, next_word(rnd))
    if kind in B_ENC:
        mem.setdefault((pc + f["imm_b"]) & M32, next_word(rnd))
        if rnd.random() < 0.3:  # make the operands equal sometimes
            regs[f["rs2"]] = regs[f["rs1"]] if f["rs2"] else regs[f["rs2"]]
    if kind != "ebreak":
        mem.setdefault((pc + 4) & M32, next_word(rnd))
    if kind == "ecall":
        for a in range(IO_BASE, IO_BASE + IO_BYTES, 4):
            mem.setdefault(a, rnd.getrandbits(32) if a >= FB_BASE else rnd.randrange(16))
    files = {"cpu/pc": "%08x" % pc, "cpu/sink": ""}
    for r in range(32):
        files["cpu/r/%02x" % r] = "%08x" % regs[r]
    for a, v in mem.items():
        files[mempath(a)] = "%08x" % (v & M32)
    return files, expect_fault


def write_case(path, files, tpl_text):
    os.makedirs(path)
    for d in ("ctl", "frames"):
        os.makedirs(os.path.join(path, d))
    os.symlink("../../shared/lut", os.path.join(path, "lut"))
    os.symlink("../../shared/tpl", os.path.join(path, "tpl"))
    files = dict(files)
    files["next.cfg"] = tpl_text
    for k, v in files.items():
        p = os.path.join(path, k)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as fh:
            fh.write(v)


def tree(path):
    out = {}
    for d, dirs, names in os.walk(path):
        rel = os.path.relpath(d, path)
        if rel == ".":
            dirs[:] = [x for x in dirs if x not in ("lut", "tpl", "status", "run")]
        for n in names:
            p = os.path.join(d, n)
            if not os.path.islink(p):
                out[os.path.relpath(p, path)] = open(p, "rb").read()
    return out


def run_curl(path):
    r = subprocess.run([CURL, "-q", "-K", "next.cfg"], cwd=path, capture_output=True)
    return path, r.returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("work")
    ap.add_argument("--per-kind", type=int, default=50)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--jobs", type=int, default=16)
    a = ap.parse_args()
    rnd = random.Random(a.seed)
    bundle = os.path.join(ROOT, "build/gen/microcode.bundle")
    tpls = {p: c for p, c in gen.parse_bundle(open(bundle, "rb").read()).items() if p.startswith("tpl/")}
    cases_dir = os.path.join(a.work, "cases")
    os.makedirs(cases_dir)
    cases = []
    for kind in gen.KINDS:
        n = 3 if kind == "ecall" else a.per_kind
        for i in range(n):
            faultable = kind in ("lb", "lbu", "lh", "lhu", "lw", "sb", "sh", "sw", "jalr")
            fault = faultable and i % 5 == 4
            files, ef = make_case(kind, rnd, fault)
            path = os.path.join(cases_dir, f"{kind}-{i:03d}")
            write_case(path, files, tpls[f"tpl/k/{kind}.cfg"])
            cases.append((kind, path, ef))
    listfile = os.path.join(a.work, "cases.txt")
    with open(listfile, "w") as fh:
        fh.write("\n".join(p for _, p, _ in cases) + "\n")
    print(f"fuzz: {len(cases)} cases written", flush=True)
    subprocess.run([os.path.join(ROOT, "build/sim/curlsim"), "--bundle", bundle, "--batch", listfile],
                   stderr=subprocess.DEVNULL)
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        rcs = dict(ex.map(run_curl, [p for _, p, _ in cases]))
    per = {}
    bad = 0
    for kind, path, ef in cases:
        sim_ok = os.path.isdir(path + ".sim")
        curl_ok = rcs[path] == 0
        if ef:
            ok = not sim_ok and not curl_ok
            why = f"expected a fault: curl rc {rcs[path]}, sim {'ran' if sim_ok else 'refused'}"
        elif not (sim_ok and curl_ok):
            ok, why = False, f"curl rc {rcs[path]}, sim {'ran' if sim_ok else 'refused'}"
        else:
            t1, t2 = tree(path), tree(path + ".sim")
            diff = [k for k in set(t1) | set(t2) if t1.get(k) != t2.get(k)]
            ok, why = not diff, f"{len(diff)} files differ, e.g. {sorted(diff)[:3]}"
        s = per.setdefault(kind, [0, 0])
        s[0 if ok else 1] += 1
        if not ok:
            bad += 1
            if bad <= 20:
                print(f"MISMATCH {path}: {why}")
    for kind in gen.KINDS:
        print(f"  {kind:7s} {per[kind][0]:4d} ok {per[kind][1]:3d} bad")
    print(f"fuzz: {len(cases) - bad} of {len(cases)} cases agree (real curl vs simulator), {bad} mismatches")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
