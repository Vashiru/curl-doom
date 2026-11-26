#!/usr/bin/env python3
"""Table and template generator for the curl machine.

Produces every lut/ table and tpl/ step template, deterministically, as a
bundle (one file in a canonical format) whose SHA-256 is the machine's
"microcode hash". The RAM disk tree and the step simulator are both built
from the same bundle, and the tree can be re-hashed to prove it matches.

    gen.py OUT_BUNDLE            write the bundle, print its hash
    gen.py --tree DIR BUNDLE     unpack a bundle into DIR (lut/, tpl/)
    gen.py --hash-tree DIR       hash lut/ and tpl/ under DIR the same way
    gen.py --stats BUNDLE        file counts and per-template lookup counts

Bundle format: for each file, sorted by path:  path NUL length NUL content.

See docs/design.md for the formats and the microcode.
"""
import hashlib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from memmap import FB_BASE, FB_BYTES, PAL_BASE, PAL_BYTES, IO_BASE, IO_FRAME, mempath  # noqa: E402

FILES = {}
READABLE = (0x10, 0x40, 0x80)   # top address byte of IO, WAD, RAM
WRITABLE = (0x10, 0x80)


def put(path, content):
    assert path not in FILES, path
    assert isinstance(content, str)
    FILES[path] = content


def put_same(path, content):
    """Like put, but a second identical definition is allowed (shared tables)."""
    if path in FILES:
        assert FILES[path] == content, path
    else:
        put(path, content)


def R(name):
    """A variable reference inside a template."""
    return "{{" + name + "}}"


# ---------------------------------------------------------------------------
# Lookup tables
# ---------------------------------------------------------------------------

def gen_luts():
    hx = ["%02x" % i for i in range(256)]
    nib = "0123456789abcdef"

    for a in range(256):
        for b in range(256):
            A, B = hx[a], hx[b]
            put(f"lut/and/{A}/{B}", hx[a & b])
            put(f"lut/or/{A}/{B}", hx[a | b])
            put(f"lut/xor/{A}/{B}", hx[a ^ b])
            put(f"lut/ucmp/{A}/{B}", "l" if a < b else "e" if a == b else "g")
            sa, sb = a - 256 * (a >> 7), b - 256 * (b >> 7)
            put(f"lut/scmp/{A}/{B}", "l" if sa < sb else "e" if sa == sb else "g")
            for c in (0, 1):
                s = a + b + c
                put(f"lut/adc/{c}/{A}/{B}", f"{s >> 8}{hx[s & 255]}")
                d = a - b - c
                put(f"lut/sbc/{c}/{A}/{B}", f"{1 if d < 0 else 0}{hx[d & 255]}")

    # combine four byte comparisons (most significant first) into a result
    for c3 in "leg":
        for c2 in "leg":
            for c1 in "leg":
                for c0 in "leg":
                    r = next((c for c in (c3, c2, c1, c0) if c != "e"), "e")
                    key = c3 + c2 + c1 + c0
                    put(f"lut/cmb/slt/{key}", "00000001" if r == "l" else "00000000")
                    # branches select [fallthrough | target] from a 16-char string
                    taken = {"beq": r == "e", "bne": r != "e", "blt": r == "l", "bge": r != "l"}
                    for use, t in taken.items():
                        put(f"lut/cmb/{use}/{key}", "8-15" if t else "0-7")

    # pc + 4 on the low 16 bits (aligned only), then carry into higher bytes
    for p1 in range(256):
        for p0 in range(0, 256, 4):
            v = (p1 << 8 | p0) + 4
            put(f"lut/inc4/{hx[p1]}/{hx[p0]}", f"{v >> 16}{hx[(v >> 8) & 255]}{hx[v & 255]}")
    for c in (0, 1):
        for x in range(256):
            v = x + c
            put(f"lut/inc/{c}/{hx[x]}", f"{v >> 8}{hx[v & 255]}")

    # instruction fields from hex digits (nibbles, most significant first: h0..h7)
    for x in range(16):
        put(f"lut/sx/{nib[x]}", "ffffffff" if x >= 8 else "00000000")
        put(f"lut/bn0/{nib[x]}", nib[(x & 7) << 1])                  # B-imm bits 3:0
        put(f"lut/jn0/{nib[x]}", nib[(x >> 1) << 1])                 # J-imm bits 3:0
        for y in range(16):
            k = nib[x] + nib[y]
            put(f"lut/reg/{k}", "%02x" % (((x << 1) | (y >> 3)) & 31))  # rd (h5,h6), rs1 (h3,h4)
            put(f"lut/reg2/{k}", "%02x" % (((x & 1) << 4) | y))          # rs2 (h1,h2)
            put(f"lut/sn1/{k}", nib[((x >> 1) << 1) | (y >> 3)])         # S/B-imm bits 7:4 (h1,h5)
            put(f"lut/sn0/{k}", nib[((x & 7) << 1) | (y >> 3)])          # S-imm bits 3:0 (h5,h6)
            put(f"lut/bn2/{k}", nib[((y >> 3) << 3) | (x & 7)])          # B-imm bits 11:8 (h0,h6)
            put(f"lut/jn2/{k}", nib[((y & 1) << 3) | (x & 7)])           # J-imm bits 11:8 (h0,h2)
            # 4-bit funnel shifts: left and right by r = 0..3
            for r in range(4):
                put(f"lut/fl/{r}/{k}", nib[((x << r) | (y >> (4 - r))) & 15])
                put(f"lut/fr/{r}/{k}", nib[(((x << 4) | y) >> r) & 15])

    # shift amount -> "r" + nibble-shift range (see shift() below)
    def shinfo(s, left):
        q, r = s // 4, s % 4
        return f"{r}{q}-{q + 8}" if left else f"{r}{7 - q}-{15 - q}"
    for b in range(256):
        put(f"lut/shl/{hx[b]}", shinfo(b & 31, True))
        put(f"lut/shr/{hx[b]}", shinfo(b & 31, False))
    for x in range(16):
        for y in range(16):
            s = ((x & 1) << 4) | y
            put(f"lut/shli/{nib[x]}{nib[y]}", shinfo(s, True))
            put(f"lut/shri/{nib[x]}{nib[y]}", shinfo(s, False))

    # register write target; x0 writes go to a sink and x0 always reads 0
    for rd in range(32):
        put(f"lut/wr/{rd:02x}", "%output{cpu/sink}" if rd == 0 else f"%output{{cpu/r/{rd:02x}}}")
    for x in range(256):
        put(f"lut/clr0/{hx[x]}", hx[x & 0xfe])

    # memory access: alignment and region checks, byte/halfword position.
    # Position k of a little-endian byte inside the 8-digit word string is at
    # characters (3-k)*2 .. (3-k)*2+1.
    def rng(a, b):
        return "%03d-%03d" % (a, b) if a <= b else "100-100"   # 100-100 = empty
    for e3 in READABLE:
        for e0 in range(256):
            dd, k = hx[e0 & 0xfc], e0 & 3
            key = f"{hx[e3]}/{hx[e0]}"
            if k == 0:
                put(f"lut/lw/{key}", hx[e0])
            if k % 2 == 0:
                put(f"lut/lh/{key}", f"{dd}{(2 - k) * 2}-{(3 - k) * 2 + 1}")
            put(f"lut/lb/{key}", f"{dd}{(3 - k) * 2}-{(3 - k) * 2 + 1}")
            if e3 in WRITABLE:
                if k == 0:
                    put(f"lut/sw/{key}", hx[e0])
                if k % 2 == 0:
                    lo = (2 - k) * 2
                    put(f"lut/sh/{key}", dd + rng(0, lo - 1) + rng(lo + 4, 7))
                lo = (3 - k) * 2
                put(f"lut/sb/{key}", dd + rng(0, lo - 1) + rng(lo + 2, 7))

    gen_m_luts()
    gen_dfa()


def gen_m_luts():
    """Tables for the M extension (multiply/divide), see mul64() and divide()."""
    hx = ["%02x" % i for i in range(256)]
    nib = "0123456789abcdef"
    for a in range(256):
        for b in range(256):
            A, B = hx[a], hx[b]
            put(f"lut/mul/{A}/{B}", "%04x" % (a * b))                    # 8x8 -> 16 bits
            # shift the pair A:B left by one bit: bit 7 of A falls out (first
            # digit), bit 7 of B moves into bit 0 of A
            put(f"lut/sl1/{A}/{B}", f"{a >> 7}{hx[((a << 1) | (b >> 7)) & 255]}")
    for k in range(8):                       # bit k of a byte, as a byte for sl1
        for x in range(256):
            put(f"lut/bit/{k}/{hx[x]}", "80" if (x >> k) & 1 else "00")
    # one restoring-division decision: the remainder shifted out a bit (o) or
    # the trial subtraction did not borrow (b == 0) -> quotient bit 1 and keep
    # the difference. Value: quotient byte so far, shifted, with the new bit,
    # then the range that selects [shifted remainder | difference].
    for o in (0, 1):
        for b in (0, 1):
            q = 1 if (o or not b) else 0
            for x in range(256):
                put(f"lut/dv/{o}/{b}/{hx[x]}", hx[((x << 1) | q) & 255] + ("8-15" if q else "0-7"))
    # sign of a word from its top digit, then the range that selects
    # [word | negated word] (or [0 | other operand]) when the word is negative
    for x in range(16):
        put(f"lut/sgr/{nib[x]}", "18-15" if x >= 8 else "00-7")
    # div: negate the quotient iff the signs differ and the divisor is not 0
    # (division by zero gives -1 whatever the dividend's sign). Z is the OR of
    # the divisor's bytes.
    for sa in (0, 1):
        for sb in (0, 1):
            for z in range(256):
                put(f"lut/dq/{sa}/{sb}/{hx[z]}", "8-15" if (sa != sb and z) else "0-7")


# ---------------------------------------------------------------------------
# Instruction decoder: a 4-step automaton over the instruction's bytes,
# least significant first. Its final state is the template name.
# ---------------------------------------------------------------------------

R_KINDS = {(0, 0): "add", (0, 0x20): "sub", (1, 0): "sll", (2, 0): "slt", (3, 0): "sltu",
           (4, 0): "xor", (5, 0): "srl", (5, 0x20): "sra", (6, 0): "or", (7, 0): "and"}
# M extension: opcode 0x33 with funct7 = 1
M_KINDS = {(0, 1): "mul", (1, 1): "mulh", (2, 1): "mulhsu", (3, 1): "mulhu",
           (4, 1): "div", (5, 1): "divu", (6, 1): "rem", (7, 1): "remu"}
R_KINDS.update(M_KINDS)
I_KINDS = {0: "addi", 2: "slti", 3: "sltiu", 4: "xori", 6: "ori", 7: "andi"}
LOADS = {0: "lb", 1: "lh", 2: "lw", 4: "lbu", 5: "lhu"}
STORES = {0: "sb", 1: "sh", 2: "sw"}
BRANCHES = {0: "beq", 1: "bne", 4: "blt", 5: "bge", 6: "bltu", 7: "bgeu"}
KINDS = (["lui", "auipc", "jal", "jalr", "fence", "ecall", "ebreak", "slli", "srli", "srai"]
         + list(R_KINDS.values()) + list(I_KINDS.values()) + list(LOADS.values())
         + list(STORES.values()) + list(BRANCHES.values()))


def decode_kind(w):
    """Reference decoder (also used to check the automaton exhaustively)."""
    op, f3, f7 = w & 0x7f, (w >> 12) & 7, w >> 25
    if op == 0x37: return "lui"
    if op == 0x17: return "auipc"
    if op == 0x6f: return "jal"
    if op == 0x67: return "jalr" if f3 == 0 else "illegal"
    if op == 0x63: return BRANCHES.get(f3, "illegal")
    if op == 0x03: return LOADS.get(f3, "illegal")
    if op == 0x23: return STORES.get(f3, "illegal")
    if op == 0x13:
        if f3 == 1: return "slli" if f7 == 0 else "illegal"
        if f3 == 5: return {0: "srli", 0x20: "srai"}.get(f7, "illegal")
        return I_KINDS[f3]
    if op == 0x33: return R_KINDS.get((f3, f7), "illegal")
    if op == 0x0f: return "fence" if f3 == 0 else "illegal"
    if op == 0x73:
        return {0x00000073: "ecall", 0x00100073: "ebreak"}.get(w, "illegal")
    return "illegal"


def gen_dfa():
    hx = ["%02x" % i for i in range(256)]
    # step 0: byte 0 -> opcode state (system needs rd bit 0 == 0 as well)
    s1 = {}
    for b in range(256):
        op = b & 0x7f
        if op == 0x73:
            s1[b] = "sys" if b == 0x73 else "illegal"
        elif op in (0x37, 0x17, 0x6f):
            s1[b] = {0x37: "lui", 0x17: "auipc", 0x6f: "jal"}[op]
        elif op in (0x67, 0x63, 0x03, 0x23, 0x13, 0x33, 0x0f):
            s1[b] = "o%02x" % op
        else:
            s1[b] = "illegal"
        put(f"lut/dfa/s/{hx[b]}", s1[b])
    finals = set(KINDS) | {"illegal"}
    states1 = sorted(set(s1.values()))
    # step 1: byte 1 carries funct3 in bits 4-6
    s2 = {}
    for st in states1:
        for b in range(256):
            f3 = (b >> 4) & 7
            if st in finals:
                n = st
            elif st == "sys":
                n = "sys1" if b == 0 else "illegal"
            else:
                op = int(st[1:], 16)
                if op == 0x67: n = "jalr" if f3 == 0 else "illegal"
                elif op == 0x63: n = BRANCHES.get(f3, "illegal")
                elif op == 0x03: n = LOADS.get(f3, "illegal")
                elif op == 0x23: n = STORES.get(f3, "illegal")
                elif op == 0x0f: n = "fence" if f3 == 0 else "illegal"
                elif op == 0x13: n = I_KINDS[f3] if f3 not in (1, 5) else "i13f%d" % f3
                elif op == 0x33: n = "r33f%d" % f3
                else: raise AssertionError(st)
            s2[(st, b)] = n
            put_same(f"lut/dfa/{st}/{hx[b]}", n)
    states2 = sorted(set(s2.values()))
    # step 2: byte 2 only matters for system instructions
    s3 = {}
    for st in states2:
        for b in range(256):
            if st == "sys1":
                n = {0x00: "sys2e", 0x10: "sys2b"}.get(b, "illegal")
            elif st in finals:
                n = st
            else:  # undecided states get a fresh name per step
                n = st + "b"
            s3[(st, b)] = n
            put_same(f"lut/dfa/{st}/{hx[b]}", n)
    # step 3: byte 3 carries funct7 in bits 1-7
    states3 = sorted(set(s3.values()))
    for st in states3:
        for b in range(256):
            f7 = b >> 1
            if st == "sys2e": n = "ecall" if b == 0 else "illegal"
            elif st == "sys2b": n = "ebreak" if b == 0 else "illegal"
            elif st == "i13f1b": n = "slli" if f7 == 0 else "illegal"
            elif st == "i13f5b": n = {0: "srli", 0x20: "srai"}.get(f7, "illegal")
            elif st.startswith("r33f"): n = R_KINDS.get((int(st[4]), f7), "illegal")
            else: n = st
            # a kind decided early passes through later steps unchanged,
            # so its table is the same at every step
            put_same(f"lut/dfa/{st}/{hx[b]}", n)


def dfa_run(w):
    st = "s"
    for i in range(4):
        st = FILES[f"lut/dfa/{st}/{(w >> (8 * i)) & 255:02x}"]
    return st


# ---------------------------------------------------------------------------
# Templates
# ---------------------------------------------------------------------------

class Tpl:
    """One straight-line curl config. Every variable name is unique."""

    def __init__(self, kind, doc):
        self.kind = kind
        self.lines = [f"# curl machine step template: {kind} (generated by gen/gen.py; do not edit)",
                      f"# {doc}", "silent", "show-error", "globoff"]
        self.names = set()
        self.lookups = 0

    def _def(self, name, rng, spec):
        assert name not in self.names, (self.kind, name)
        assert '"' not in spec and "\\" not in spec
        self.names.add(name)
        self.lines.append(f'expand-variable "{name}{"[" + rng + "]" if rng else ""}{spec}"')

    def at(self, name, path, rng=None):
        """name := contents of file at path (optionally a byte range). One lookup."""
        self.lookups += 1
        self._def(name, rng, "@" + path)
        return R(name)

    def eq(self, name, content, rng=None):
        """name := content (optionally a byte range of it). No file access."""
        self._def(name, rng, "=" + content)
        return R(name)

    def finish(self, next_kind_expr, writes):
        self.lines.append(f'expand-url "file:///proc/self/cwd/tpl/k/{next_kind_expr}.cfg"')
        self.lines.append('output "next.cfg"')
        if writes:
            self.lines.append(f'expand-write-out "{"".join(writes)}"')
        put(f"tpl/k/{self.kind}.cfg", "\n".join(self.lines) + "\n")


def word_bytes(t, prefix, wexpr):
    """Slice an 8-digit word into bytes; returns [b0, b1, b2, b3] (LSB first)."""
    return [t.eq(f"{prefix}{k}", wexpr, f"{(3 - k) * 2}-{(3 - k) * 2 + 1}") for k in range(4)]


def nibble_bytes(nibs):
    """8 nibble expressions (MSB first) -> byte expressions [b0..b3]."""
    return [nibs[6 - 2 * k] + nibs[7 - 2 * k] for k in range(4)]


def W(bs):
    return bs[3] + bs[2] + bs[1] + bs[0]


def add32(t, out, A, B, table="adc"):
    """out := A + B (or A - B with table='sbc'); byte expressions, LSB first."""
    c, res = "0", []
    for k in range(4):
        tk = t.at(f"{out}t{k}", f"lut/{table}/{c}/{A[k]}/{B[k]}")
        res.append(t.eq(f"{out}{k}", tk, "1-2"))
        if k < 3:
            c = t.eq(f"{out}c{k}", tk, "0-0")
    return res


def sub32_borrow(t, out, A, B):
    """out := A - B; returns (bytes, final borrow digit)."""
    c, res = "0", []
    for k in range(4):
        tk = t.at(f"{out}t{k}", f"lut/sbc/{c}/{A[k]}/{B[k]}")
        res.append(t.eq(f"{out}{k}", tk, "1-2"))
        c = t.eq(f"{out}c{k}", tk, "0-0")
    return res, c


def neg32(t, out, A):
    """out := -A (two's complement), as 0 - A."""
    return add32(t, out, ["00"] * 4, A, "sbc")


def mul64(t, out, A, B, nb):
    """The low nb bytes (4 or 8) of the unsigned product A * B; byte
    expressions, LSB first.

    Row i is a_i * B (40 bits): the 16-bit products lut/mul/a_i/b_j summed
    with one carry chain (low byte of p_ij + high byte of p_i,j-1). The rows
    are then added at byte offsets 1, 2, 3. Only the bytes below nb are
    computed: 22 lookups for mul, 47 for the full 64 bits."""
    rows = []
    for i in range(4):
        need = min(5, nb - i)            # bytes of row i that land below nb
        p = [t.at(f"{out}p{i}{j}", f"lut/mul/{A[i]}/{B[j]}") for j in range(min(4, need))]
        lo = [t.eq(f"{out}l{i}{j}", p[j], "2-3") for j in range(len(p))]
        hi = [t.eq(f"{out}h{i}{j}", p[j], "0-1") if j + 1 < need else None for j in range(len(p))]
        r, c = [lo[0]], "0"
        for k in range(1, need):
            if k < 4:
                s = t.at(f"{out}s{i}{k}", f"lut/adc/{c}/{lo[k]}/{hi[k - 1]}")
            else:                        # a_i * B < 2^40: no carry out of byte 4
                s = t.at(f"{out}s{i}{k}", f"lut/inc/{c}/{hi[3]}")
            r.append(t.eq(f"{out}r{i}{k}", s, "1-2"))
            c = t.eq(f"{out}c{i}{k}", s, "0-0")
        rows.append(r)
    acc = rows[0]                        # bytes 0 .. min(nb, 5) - 1
    for i in range(1, len(rows)):
        row, c, new = rows[i], "0", list(acc[:i])
        for k in range(i, min(nb, i + len(row))):
            if k < len(acc):
                s = t.at(f"{out}a{i}{k}", f"lut/adc/{c}/{acc[k]}/{row[k - i]}")
            else:                        # the sum so far has no byte k yet
                s = t.at(f"{out}a{i}{k}", f"lut/inc/{c}/{row[k - i]}")
            new.append(t.eq(f"{out}b{i}{k}", s, "1-2"))
            c = t.eq(f"{out}d{i}{k}", s, "0-0")
        acc = new
    assert len(acc) == nb
    return acc


def divide(t, out, A, D):
    """Unsigned 32-bit restoring division, unrolled: (quotient, remainder) as
    byte expressions, LSB first. Each of the 32 rounds shifts the next
    dividend bit into the remainder (lut/bit, lut/sl1), subtracts the divisor
    (lut/sbc) and lets lut/dv pick the quotient bit and which remainder to
    keep: 10 lookups a round. Division by zero gives quotient 0xffffffff and
    remainder A, as RISC-V requires, without a special case."""
    R = ["00"] * 4
    Q = [None] * 4
    qacc = "00"
    for i in range(32):
        j, k = 3 - i // 8, 7 - i % 8      # dividend byte and bit for this round
        n = f"{out}{i}_"
        bb = t.at(n + "i", f"lut/bit/{k}/{A[j]}")
        s3 = t.at(n + "s", f"lut/sl1/{R[3]}/{R[2]}")
        o = t.eq(n + "o", s3, "0-0")
        sh = [t.at(n + "x0", f"lut/sl1/{R[0]}/{bb}", "1-2"),
              t.at(n + "x1", f"lut/sl1/{R[1]}/{R[0]}", "1-2"),
              t.at(n + "x2", f"lut/sl1/{R[2]}/{R[1]}", "1-2"),
              t.eq(n + "x3", s3, "1-2")]
        diff, borrow = sub32_borrow(t, n + "d", sh, D)
        dv = t.at(n + "v", f"lut/dv/{o}/{borrow}/{'00' if i % 8 == 0 else qacc}")
        qacc = t.eq(n + "q", dv, "0-1")
        both = t.eq(n + "w", W(sh) + W(diff), t.eq(n + "g", dv, "2-"))
        R = word_bytes(t, n + "r", both)
        if i % 8 == 7:
            Q[j] = qacc
    return Q, R


def abs32(t, out, wexpr, A):
    """|A| for a signed word: returns (bytes, sign digit, negate-range)."""
    top = t.eq(f"{out}t", wexpr, "0-0")
    g = t.at(f"{out}g", f"lut/sgr/{top}")
    sign, rg = t.eq(f"{out}s", g, "0-0"), t.eq(f"{out}r", g, "1-")
    neg = neg32(t, f"{out}n", A)
    return word_bytes(t, f"{out}u", t.eq(f"{out}w", wexpr + W(neg), rg)), sign, rg


def gen_m_template(s, kind):
    """rd := rs1 (mul|mulh|mulhsu|mulhu|div|divu|rem|remu) rs2."""
    t = s.t
    A, B = s.ab(), s.bb()
    if kind == "mul":
        return W(mul64(t, "m", A, B, 4))
    if kind.startswith("mulh"):
        P = mul64(t, "m", A, B, 8)
        hi = P[4:]
        if kind in ("mulh", "mulhsu"):   # signed rs1: subtract rs2 if rs1 < 0
            ga = t.at("ga", f"lut/sgr/{t.eq('at', s.a(), '0-0')}")
            sel = word_bytes(t, "ka", t.eq("kw", "00000000" + s.b(), t.eq("kr", ga, "1-")))
            hi = add32(t, "ha", hi, sel, "sbc")
        if kind == "mulh":               # signed rs2: subtract rs1 if rs2 < 0
            gb = t.at("gb", f"lut/sgr/{t.eq('bt', s.b(), '0-0')}")
            sel = word_bytes(t, "kb", t.eq("jw", "00000000" + s.a(), t.eq("jr", gb, "1-")))
            hi = add32(t, "hb", hi, sel, "sbc")
        return W(hi)
    if kind in ("divu", "remu"):
        Q, Rm = divide(t, "q", A, B)
        return W(Q if kind == "divu" else Rm)
    # signed: divide the magnitudes, then fix the signs
    UA, sa, ra = abs32(t, "ua", s.a(), A)
    UB, sb, _ = abs32(t, "ub", s.b(), B)
    Q, Rm = divide(t, "q", UA, UB)
    if kind == "rem":                    # the remainder has the dividend's sign
        nr = neg32(t, "nr", Rm)
        return t.eq("v", W(Rm) + W(nr), ra)
    z1 = t.at("z1", f"lut/or/{B[3]}/{B[2]}")
    z2 = t.at("z2", f"lut/or/{B[1]}/{B[0]}")
    z = t.at("z", f"lut/or/{z1}/{z2}")
    dq = t.at("dq", f"lut/dq/{sa}/{sb}/{z}")
    nq = neg32(t, "nq", Q)
    return t.eq("v", W(Q) + W(nq), dq)


def bitwise(t, out, op, A, B):
    return [t.at(f"{out}{k}", f"lut/{op}/{A[k]}/{B[k]}") for k in range(4)]


def compare(t, out, A, B, signed):
    cs = [t.at(f"{out}{k}", f"lut/{'scmp' if (signed and k == 3) else 'ucmp'}/{A[k]}/{B[k]}")
          for k in range(4)]
    return cs[3] + cs[2] + cs[1] + cs[0]


def shift(t, out, wexpr, info_path, kind):
    """Shift the 8-digit word wexpr. info = r + nibble range (see lut/shl)."""
    info = t.at(f"{out}i", info_path)
    r = t.eq(f"{out}r", info, "0-0")
    rg = t.eq(f"{out}g", info, "1-")
    if kind == "sll":
        padded = wexpr + "00000000"
    elif kind == "srl":
        padded = "00000000" + wexpr
    else:  # sra: pad with the sign
        top = t.eq(f"{out}top", wexpr, "0-0")
        padded = t.at(f"{out}sg", f"lut/sx/{top}") + wexpr
    x = t.eq(f"{out}x", padded, rg)              # 9 nibbles
    xs = [t.eq(f"{out}n{j}", x, f"{j}-{j}") for j in range(9)]
    tab = "fl" if kind == "sll" else "fr"
    outn = [t.at(f"{out}{j}", f"lut/{tab}/{r}/{xs[j]}{xs[j + 1]}") for j in range(8)]
    return "".join(outn)


class Step:
    """Common prologue (fetch + decode fields) and epilogue for a kind."""

    def __init__(self, kind, doc):
        self.t = t = Tpl(kind, doc)
        t.at("pc", "cpu/pc")
        self.p = word_bytes(t, "p", R("pc"))
        t.at("in", "mem/{}/{}/{}/{}".format(*reversed(self.p)))
        self.h = [t.eq(f"h{i}", R("in"), f"{i}-{i}") for i in range(8)]
        self._rd = self._a = self._b = self._pc4 = None

    # fields
    def rd(self):
        if not self._rd:
            self._rd = self.t.at("rd", f"lut/reg/{self.h[5]}{self.h[6]}")
        return self._rd

    def a(self):  # rs1 as a word
        if not self._a:
            rs1 = self.t.at("rs1", f"lut/reg/{self.h[3]}{self.h[4]}")
            self._a = self.t.at("a", f"cpu/r/{rs1}")
        return self._a

    def b(self):  # rs2 as a word
        if not self._b:
            rs2 = self.t.at("rs2", f"lut/reg2/{self.h[1]}{self.h[2]}")
            self._b = self.t.at("b", f"cpu/r/{rs2}")
        return self._b

    def ab(self):
        return word_bytes(self.t, "a", self.a())

    def bb(self):
        return word_bytes(self.t, "b", self.b())

    def imm_i(self):
        """I-immediate as bytes [b0..b3]: 5 sign nibbles, then h0 h1 h2."""
        h, t = self.h, self.t
        sx = t.at("isx", f"lut/sx/{h[0]}")
        s1 = t.eq("isx1", sx, "0-0")
        return [h[1] + h[2], s1 + h[0], s1 + s1, s1 + s1]

    def imm_s(self):
        h, t = self.h, self.t
        sx = t.at("isx", f"lut/sx/{h[0]}")
        s1 = t.eq("isx1", sx, "0-0")
        n1 = t.at("sn1", f"lut/sn1/{h[1]}{h[5]}")
        n0 = t.at("sn0", f"lut/sn0/{h[5]}{h[6]}")
        return [n1 + n0, s1 + h[0], s1 + s1, s1 + s1]

    def imm_b(self):
        h, t = self.h, self.t
        sx = t.at("isx", f"lut/sx/{h[0]}")
        s1 = t.eq("isx1", sx, "0-0")
        n2 = t.at("bn2", f"lut/bn2/{h[0]}{h[6]}")
        n1 = t.at("sn1", f"lut/sn1/{h[1]}{h[5]}")
        n0 = t.at("bn0", f"lut/bn0/{h[5]}")
        return [n1 + n0, s1 + n2, s1 + s1, s1 + s1]

    def imm_j(self):
        h, t = self.h, self.t
        sx = t.at("isx", f"lut/sx/{h[0]}")
        s1 = t.eq("isx1", sx, "0-0")
        n2 = t.at("jn2", f"lut/jn2/{h[0]}{h[2]}")
        n0 = t.at("jn0", f"lut/jn0/{h[2]}")
        # nibbles: s s s h3 h4 jn2 h1 jn0
        return [h[1] + n0, h[4] + n2, s1 + h[3], s1 + s1]

    def imm_u_word(self):
        h = self.h
        return h[0] + h[1] + h[2] + h[3] + h[4] + "000"

    def pc4(self):
        """pc + 4 as bytes [b0..b3]."""
        if not self._pc4:
            t, p = self.t, self.p
            q = t.at("zq", f"lut/inc4/{p[1]}/{p[0]}")
            n0, n1, c1 = t.eq("zq0", q, "3-4"), t.eq("zq1", q, "1-2"), t.eq("zqc", q, "0-0")
            u = t.at("zu", f"lut/inc/{c1}/{p[2]}")
            n2, c2 = t.eq("zu2", u, "1-2"), t.eq("zuc", u, "0-0")
            v = t.at("zv", f"lut/inc/{c2}/{p[3]}")
            n3 = t.eq("zv3", v, "1-2")
            self._pc4 = [n0, n1, n2, n3]
        return self._pc4

    def write_rd(self, wexpr):
        w = self.t.at("wr", f"lut/wr/{self.rd()}")
        return [w, wexpr]

    def finish(self, writes, npc=None):
        """Fetch the instruction at npc (bytes), decode its kind, emit the step."""
        t = self.t
        npc = npc or self.pc4()
        t.at("ni", "mem/{}/{}/{}/{}".format(*reversed(npc)))
        nb = word_bytes(t, "nb", R("ni"))
        st = "s"
        for i in range(4):
            st = t.at(f"k{i}", f"lut/dfa/{st}/{nb[i]}")
        t.finish(st, writes + ["%output{cpu/pc}", W(npc)])


def gen_templates():
    # --- register-register ---
    for kind in R_KINDS.values():
        s = Step(kind, "R-type: rd := rs1 op rs2" + (" (M extension)" if kind in M_KINDS.values() else ""))
        t = s.t
        if kind in M_KINDS.values():
            v = gen_m_template(s, kind)
        elif kind in ("add", "sub"):
            v = W(add32(t, "r", s.ab(), s.bb(), "adc" if kind == "add" else "sbc"))
        elif kind in ("and", "or", "xor"):
            v = W(bitwise(t, "r", kind, s.ab(), s.bb()))
        elif kind in ("slt", "sltu"):
            c = compare(t, "c", s.ab(), s.bb(), signed=kind == "slt")
            v = t.at("r", f"lut/cmb/slt/{c}")
        else:
            b0 = t.eq("b0", s.b(), "6-7")
            v = shift(t, "r", s.a(), f"lut/{'shl' if kind == 'sll' else 'shr'}/{b0}", kind)
        s.finish(s.write_rd(v))

    # --- register-immediate ---
    for kind in list(I_KINDS.values()) + ["slli", "srli", "srai"]:
        s = Step(kind, "I-type: rd := rs1 op imm")
        t = s.t
        if kind == "addi":
            v = W(add32(t, "r", s.ab(), s.imm_i()))
        elif kind in ("xori", "ori", "andi"):
            v = W(bitwise(t, "r", kind[:-1], s.ab(), s.imm_i()))
        elif kind in ("slti", "sltiu"):
            c = compare(t, "c", s.ab(), s.imm_i(), signed=kind == "slti")
            v = t.at("r", f"lut/cmb/slt/{c}")
        else:
            h = s.h
            info = f"lut/{'shli' if kind == 'slli' else 'shri'}/{h[1]}{h[2]}"
            v = shift(t, "r", s.a(), info, kind[:-1])
        s.finish(s.write_rd(v))

    # --- upper immediates, jumps ---
    s = Step("lui", "rd := imm << 12")
    s.finish(s.write_rd(s.imm_u_word()))

    s = Step("auipc", "rd := pc + (imm << 12)")
    h = s.h
    v = W(add32(s.t, "r", s.p, ["00", h[4] + "0", h[2] + h[3], h[0] + h[1]]))
    s.finish(s.write_rd(v))

    s = Step("jal", "rd := pc + 4; pc := pc + imm")
    link = W(s.pc4())
    tgt = add32(s.t, "j", s.p, s.imm_j())
    s.finish(s.write_rd(link), npc=tgt)

    s = Step("jalr", "rd := pc + 4; pc := (rs1 + imm) & ~1")
    link = W(s.pc4())
    tgt = add32(s.t, "j", s.ab(), s.imm_i())
    tgt[0] = s.t.at("jz", f"lut/clr0/{tgt[0]}")
    s.finish(s.write_rd(link), npc=tgt)

    # --- branches ---
    for kind in BRANCHES.values():
        s = Step(kind, "if (rs1 cmp rs2) pc := pc + imm else pc := pc + 4")
        t = s.t
        c = compare(t, "c", s.ab(), s.bb(), signed=kind in ("blt", "bge"))
        use = kind.rstrip("u") if kind in ("bltu", "bgeu") else kind
        sel = t.at("sel", f"lut/cmb/{use}/{c}")
        tgt = add32(t, "j", s.p, s.imm_b())
        both = t.eq("npc", W(s.pc4()) + W(tgt), sel)
        npc = word_bytes(t, "np", both)
        s.finish([], npc=npc)

    # --- loads ---
    for kind in LOADS.values():
        s = Step(kind, "rd := memory[rs1 + imm]")
        t = s.t
        e = add32(t, "e", s.ab(), s.imm_i())
        tab = {"lw": "lw", "lh": "lh", "lhu": "lh", "lb": "lb", "lbu": "lb"}[kind]
        aux = t.at("ma", f"lut/{tab}/{e[3]}/{e[0]}")
        if kind == "lw":
            v = t.at("v", f"mem/{e[3]}/{e[2]}/{e[1]}/{e[0]}")
        else:
            dd = t.eq("dd", aux, "0-1")
            rg = t.eq("rg", aux, "2-")
            x = t.at("x", f"mem/{e[3]}/{e[2]}/{e[1]}/{dd}", rg)
            n = 6 if tab == "lb" else 4
            if kind in ("lb", "lh"):
                top = t.eq("xt", x, "0-0")
                sg = t.at("xs", f"lut/sx/{top}")
                v = t.eq("xp", sg, f"0-{n - 1}") + x
            else:
                v = "0" * n + x
        s.finish(s.write_rd(v))

    # --- stores ---
    for kind in STORES.values():
        s = Step(kind, "memory[rs1 + imm] := rs2 (sb/sh merge into the old word)")
        t = s.t
        e = add32(t, "e", s.ab(), s.imm_s())
        aux = t.at("ma", f"lut/{kind}/{e[3]}/{e[0]}")
        if kind == "sw":
            path = f"mem/{e[3]}/{e[2]}/{e[1]}/{e[0]}"
            t.at("old", path)                      # guard: the word must exist
            new = s.b()
        else:
            dd = t.eq("dd", aux, "0-1")
            path = f"mem/{e[3]}/{e[2]}/{e[1]}/{dd}"
            pre = t.at("pre", path, t.eq("pr", aux, "2-8"))
            suf = t.at("suf", path, t.eq("sf", aux, "9-15"))
            mid = t.eq("nv", s.b(), "6-7" if kind == "sb" else "4-7")
            new = pre + mid + suf
        s.finish(["%output{" + path + "}", new])

    # --- misc ---
    s = Step("fence", "no-op (single in-order hart)")
    s.finish([])

    s = Step("ebreak", "halt: pc := pc + 4, then the halted template forever")
    t = s.t
    n = s.pc4()
    t.finish("halted", ["%output{cpu/pc}", W(n), "%output{ctl/halted}halted",
                        "%output{ctl/stop}halted by ebreak"])

    s = Step("ecall", "frame ready: copy framebuffer + palette to frames/<n>.hex")
    t = s.t
    fn = t.at("fn", mempath(IO_BASE + IO_FRAME))
    refs = []
    for i, a in enumerate(list(range(FB_BASE, FB_BASE + FB_BYTES, 4)) +
                          list(range(PAL_BASE, PAL_BASE + PAL_BYTES, 4))):
        refs.append(t.at(f"f{i}", mempath(a)))
    s.finish(["%output{frames/" + fn + ".hex}"] + refs)

    # --- control templates (not instructions) ---
    # boot: execute nothing, just select the template for the instruction at
    # pc. Every machine state (fresh, handoff, snapshot) starts with it.
    t = Tpl("boot", "start or resume: select the template for the instruction at pc")
    t.at("pc", "cpu/pc")
    p = word_bytes(t, "p", R("pc"))
    t.at("ni", "mem/{}/{}/{}/{}".format(*reversed(p)))
    nb = word_bytes(t, "nb", R("ni"))
    st = "s"
    for i in range(4):
        st = t.at(f"k{i}", f"lut/dfa/{st}/{nb[i]}")
    t.finish(st, [])

    put("tpl/k/halted.cfg", "\n".join([
        "# curl machine: halted. Re-selects itself and keeps ctl/stop set.",
        "silent", "show-error", "globoff",
        'url "file:///proc/self/cwd/tpl/k/halted.cfg"',
        'output "next.cfg"',
        'write-out "%output{ctl/stop}halted by ebreak"']) + "\n")
    put("tpl/k/illegal.cfg", "\n".join([
        "# curl machine: illegal instruction. Reading a file that does not exist",
        "# makes curl exit 26 before any transfer, which stops the driver.",
        "silent", "show-error", "globoff",
        'variable "illegal@lut/ILLEGAL-INSTRUCTION-AT-PC"',
        'url "file:///proc/self/cwd/tpl/k/illegal.cfg"',
        'output "next.cfg"']) + "\n")


# ---------------------------------------------------------------------------

def generate():
    FILES.clear()
    gen_luts()
    gen_templates()
    return FILES


def serialize(files):
    out = bytearray()
    for p in sorted(files):
        c = files[p].encode()
        out += p.encode() + b"\0" + str(len(c)).encode() + b"\0" + c
    return bytes(out)


def parse_bundle(data):
    files, i = {}, 0
    while i < len(data):
        j = data.index(b"\0", i)
        k = data.index(b"\0", j + 1)
        n = int(data[j + 1:k])
        files[data[i:j].decode()] = data[k + 1:k + 1 + n].decode()
        i = k + 1 + n
    return files


def tree_files(root):
    files = {}
    for top in ("lut", "tpl"):
        for d, _, names in os.walk(os.path.join(root, top)):
            for n in names:
                p = os.path.join(d, n)
                with open(p, "rb") as f:
                    files[os.path.relpath(p, root)] = f.read().decode()
    return files


def self_check(files):
    # the automaton agrees with the reference decoder on sampled words,
    # including every opcode/funct3/funct7 combination
    import random
    rnd = random.Random(1)
    words = [rnd.getrandbits(32) for _ in range(200000)]
    for op in range(128):
        for f3 in range(8):
            for f7 in range(128):
                words.append(op | (f3 << 12) | (f7 << 25) | (rnd.getrandbits(13) << 7 & 0xf8f80))
    words += [0x00000073, 0x00100073, 0x0ff0000f, 0x00000013, 0x80000073, 0x00200073]
    for w in words:
        assert dfa_run(w) == decode_kind(w), hex(w)
    for k in KINDS + ["halted", "illegal", "boot"]:
        assert f"tpl/k/{k}.cfg" in files, k


def main(argv):
    if argv[:1] == ["--tree"]:
        root, bundle = argv[1], argv[2]
        files = parse_bundle(open(bundle, "rb").read())
        for p, c in files.items():
            full = os.path.join(root, p)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            with open(full, "wb") as f:
                f.write(c.encode())
        print(f"wrote {len(files)} files under {root}")
        return
    if argv[:1] == ["--hash-tree"]:
        print(hashlib.sha256(serialize(tree_files(argv[1]))).hexdigest())
        return
    if argv[:1] == ["--stats"]:
        files = parse_bundle(open(argv[1], "rb").read())
        tables = {}
        for p in files:
            if p.startswith("lut/"):
                tables[p.split("/")[1]] = tables.get(p.split("/")[1], 0) + 1
        for k, v in sorted(tables.items(), key=lambda kv: -kv[1]):
            print(f"lut/{k:8s} {v:8d}")
        print(f"total lut files {sum(tables.values())}, templates "
              f"{sum(1 for p in files if p.startswith('tpl/'))}")
        for p in sorted(files):
            if p.startswith("tpl/"):
                c = files[p]
                print(f"{p:24s} lookups {c.count('@')} lines {c.count(chr(10))}")
        return
    out = argv[0]
    files = generate()
    self_check(files)
    data = serialize(files)
    with open(out, "wb") as f:
        f.write(data)
    h = hashlib.sha256(data).hexdigest()
    with open(out + ".sha256", "w") as f:
        f.write(h + "\n")
    print(f"{len(files)} files, {len(data)} bytes, sha256 {h}")


if __name__ == "__main__":
    main(sys.argv[1:])
