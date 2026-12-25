#!/usr/bin/env python3
"""
libm-tables.py - the constants of libc/src/math.cee and the values its tests check, worked out at 200 bits.

The C library's mathematics (libc/src/math.cee) works in pairs of doubles, and its tables are pairs too: each is the
double nearest a value, and the double nearest what is left. This makes them, and the test vectors: arguments chosen by
hand and at random, with each function's correctly rounded result (tests/host/math/vectors.h for the host test, and
the shorter list in userland/tests/mathtest.cee, which runs on the target). Everything is made between a pair of
marker lines, so a run changes nothing else, and --check compares only.

    python3 -m pip install mpmath      # the one thing it needs, on the machine that makes the tables, never the build
    python3 tools/libm-tables.py       # write
    python3 tools/libm-tables.py --check
"""

import argparse
import random
import re
import struct
import sys
from pathlib import Path

try:
    import mpmath
    from mpmath import mp, mpf
except ImportError:
    sys.exit("libm-tables: this needs mpmath (python3 -m pip install mpmath)")

ROOT = Path(__file__).resolve().parent.parent
MATH = ROOT / "libc/src/math.cee"
VECTORS = ROOT / "tests/host/math/vectors.h"
TARGET = ROOT / "userland/tests/mathtest.cee"
BEGIN, END = "// tools/libm-tables.py: begin", "// tools/libm-tables.py: end"
mp.prec = 240


def nearest(v) -> float:
    """The double nearest v (ties to even), subnormals and overflow included; mpmath's own float() rounds twice there."""
    v = mpf(v)
    if v == 0 or mpmath.isnan(v) or mpmath.isinf(v):
        return float(v)
    e = max(mpmath.frexp(v)[1] - 53, -1074)
    n = int(mpmath.nint(mpmath.ldexp(v, -e)))
    if e > 971 or (e == 971 and abs(n) >= 1 << 53):
        return float("inf") if v > 0 else float("-inf")
    return mpmath.libmp.to_float(mpmath.ldexp(mpf(n), e)._mpf_) if n else (0.0 if v > 0 else -0.0)


def bits(x: float) -> int:
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def unbits(n: int) -> float:
    return struct.unpack("<d", struct.pack("<Q", n))[0]


def lit(x: float) -> str:
    """A CeeSafe literal for the double x: repr's digits read back to the same double."""
    text = repr(x)
    if "e" in text and "." not in text:
        text = text.replace("e", ".0e")
    return text


def pair(v) -> tuple[float, float]:
    hi = nearest(v)
    return hi, nearest(mpf(v) - mpf(hi))


def cut(v, places: int) -> float:
    """v rounded to `places` significant bits, for products that must be exact."""
    e = mpmath.frexp(v)[1] - places
    return float(mpmath.ldexp(mpmath.nint(mpmath.ldexp(v, -e)), e))


def rows(values, per: int = 4) -> list[str]:
    values = [lit(v) for v in values]
    return ["    " + ", ".join(values[i:i + per]) + "," for i in range(0, len(values), per)]


def table(name: str, comment: str, values) -> list[str]:
    return [f"/// {comment}", f"static {name}: [f64; {len(values)}] = ["] + rows(values) + ["];", ""]


def dd_table(name: str, comment: str, values) -> list[str]:
    flat = [x for v in values for x in pair(v)]
    return table(name, comment, flat)


def scalar(name: str, comment: str, value: float) -> list[str]:
    return [f"const {name}: f64 = {lit(value)}; // {comment}"]


def tables() -> list[str]:
    out: list[str] = []
    ln2, pi = mpmath.log(2), mpmath.pi
    # exp: 2^(j/64), and ln 2 / 64 in three parts, the first two short enough that k times each is exact
    step = ln2 / 64
    s1 = cut(step, 34)
    s2 = cut(step - s1, 34)
    out += scalar("STEP1", "ln 2 / 64, 34 bits of it", s1)
    out += scalar("STEP2", "the next 34", s2)
    out += scalar("STEP3", "the rest", nearest(step - s1 - s2))
    out += scalar("STEPS", "64 / ln 2", nearest(1 / step))
    l1 = cut(ln2, 40)
    out += scalar("LN2A", "ln 2, 40 bits of it", l1)
    for name, v, what in (("LN2B", ln2 - l1, "the rest of ln 2"),):
        hi, lo = pair(v)
        out += scalar(name + "_HI", what, hi) + scalar(name + "_LO", what + ", lower part", lo)
    for name, v, what in (("LN2", ln2, "ln 2"), ("INVLN2", 1 / ln2, "1 / ln 2"),
                          ("INVLN10", 1 / mpmath.log(10), "1 / ln 10"), ("PIO2", pi / 2, "pi / 2"), ("PI", pi, "pi"),
                          ("LNROOT2PI", mpmath.log(2 * pi) / 2, "ln(2 pi) / 2"),
                          ("LNPI", mpmath.log(pi), "ln pi"),
                          ("TWOROOTPI", 2 / mpmath.sqrt(pi), "2 / sqrt(pi)"),
                          ("ONE_EULER", 1 - mpmath.euler, "1 - Euler's constant"),
                          ("SIXTH", mpf(1) / 6, "1 / 6"), ("THIRD", mpf(1) / 3, "1 / 3")):
        hi, lo = pair(v)
        out += scalar(name + "_HI", what, hi) + scalar(name + "_LO", what + ", lower part", lo)
    # pi/2 in parts of 32 bits: k (at most 2^20) times each is exact
    rest = pi / 2
    for i in range(1, 4):
        part = cut(rest, 32)
        out += scalar(f"PIO2_{i}", "pi / 2, 32 bits at a time", part)
        rest -= part
    out += scalar("PIO2_4", "pi / 2, the rest", nearest(rest))
    out += scalar("TWOOPI", "2 / pi", nearest(2 / pi))
    out.append("")
    out += dd_table("EXP_T", "2^(j/64), j from 0 to 63.", [mpf(2) ** (mpf(j) / 64) for j in range(64)])
    # ln: for m in [j/128, (j+1)/128), c is near 1/m with 10 bits, and exactly 1 on both sides of 1
    cs, logs = [], []
    for j in range(90, 182):
        c = 1.0 if j in (127, 128) else round(1024 / ((j + 0.5) / 128)) / 1024
        if c > 1:
            c = round(512 / ((j + 0.5) / 128)) / 512
        cs.append(c)
        logs.append(-mpmath.log(mpf(c)))
    out += table("LN_C", "ln: a short c near 1/m for m from j/128 to (j+1)/128, j from 90.", cs)
    out += dd_table("LN_T", "-ln c for each of them.", logs)
    out += dd_table("ATAN_T", "The angle whose tangent is j/64, j from 0 to 64.",
                    [mpmath.atan(mpf(j) / 64) for j in range(65)])
    # erf at the middles of the sixteenths of [0, 1), and its slope there
    mid = [(mpf(j) + mpf(1) / 2) / 16 for j in range(16)]
    out += dd_table("ERF_T", "erf at (j + 1/2) / 16.", [mpmath.erf(c) for c in mid])
    out += dd_table("ERF_D", "erf's slope there: 2 / sqrt(pi) * e^(-c^2).",
                    [2 / mpmath.sqrt(pi) * mpmath.exp(-c * c) for c in mid])
    # erfc for x >= 1: x * e^(x^2) * erfc(x) as a function of s = 1/x^2 on (0, 1], a polynomial for each 32nd
    n, degree = 32, 11
    flat = []
    for j in range(n):
        c = (mpf(j) + mpf(1) / 2) / n
        cof = chebyshev(erfcx_of_s, mpf(j) / n, mpf(j + 1) / n, c, degree)
        flat += [*pair(cof[0]), *pair(cof[1]), *(nearest(v) for v in cof[2:])]
    out += table("ERFC_T", "x e^(x^2) erfc(x) in powers of s - c, s = 1/x^2, c the middle of the j-th 32nd: two pairs, "
                           "then ten.", flat)
    # lgamma near 1 and 2: (-1)^k (zeta(k) - 1) / k
    cof = [(-1) ** k * (mpmath.zeta(k) - 1) / k for k in range(2, 32)]
    out += dd_table("LG_LOW", "lgamma near 2: (-1)^k (zeta(k) - 1) / k for k = 2, 3 and 4.", cof[:3])
    out += table("LG_T", "The same from k = 5 to 31.", [nearest(v) for v in cof[3:]])
    # 2/pi's bits, after 64 zero bits
    mp.prec = 1600
    n = int(mpmath.floor(mpmath.ldexp(2 / mpmath.pi, 64 * 21)))
    mp.prec = 240
    words = [0] + [(n >> (64 * (20 - i))) & (2 ** 64 - 1) for i in range(21)]
    out += ["/// 2 / pi's first 1344 bits, after 64 zeros.", f"static TWOOPI_BITS: [u64; {len(words)}] = ["]
    out += ["    " + ", ".join(f"0x{w:016x}" for w in words[i:i + 4]) + "," for i in range(0, len(words), 4)] + ["];"]
    return out


def erfcx_of_s(s):
    if s == 0:
        return 1 / mpmath.sqrt(mpmath.pi)
    x = 1 / mpmath.sqrt(s)
    if x > 60:  # the asymptotic series, long past where it can be told from the function
        total, term = mpf(1), mpf(1)
        for k in range(1, 40):
            term *= -(2 * k - 1) * s / 2
            total += term
        return total / mpmath.sqrt(mpmath.pi)
    return x * mpmath.exp(x * x) * mpmath.erfc(x)


def chebyshev(f, a, b, c, degree: int):
    """f on [a, b] through the Chebyshev points, as coefficients of powers of (s - c)."""
    points = [(a + b) / 2 + (b - a) / 2 * mpmath.cos(mpmath.pi * (2 * i + 1) / (2 * (degree + 1))) for i in range(degree + 1)]
    rows_ = mpmath.matrix(degree + 1, degree + 1)
    right = mpmath.matrix(degree + 1, 1)
    for i, s in enumerate(points):
        for k in range(degree + 1):
            rows_[i, k] = (s - c) ** k
        right[i] = f(s)
    return list(mpmath.lu_solve(rows_, right))


def widely(f):
    """f at enough bits for an argument of any size: an angle of 2^1000 loses a thousand of them."""
    def at(x):
        saved, mp.prec = mp.prec, 1400
        try:
            return f(x)
        finally:
            mp.prec = saved
    return at


def spread(low: int, high: int, signed: bool = True):
    """An argument of any size from 2^low to 2^high."""
    return lambda r: (r.choice((-1, 1)) if signed else 1) * r.uniform(1, 2) * 2.0 ** r.randint(low, high - 1)


def within(a: float, b: float):
    return lambda r: r.uniform(a, b)


# name in C, the function, arguments worth a row of their own, how to draw others
UNARY = (
    ("exp", mpmath.exp, (1.0, -1.0, 1e-10, 709.5, -740.25), (within(-740, 709), within(-1, 1))),
    ("exp2", lambda x: mpf(2) ** x, (0.5, 10.0, -1074.0, 1023.5), (within(-1070, 1023), within(-1, 1))),
    ("expm1", mpmath.expm1, (1e-5, -0.5, 39.75, -45.0), (within(-40, 700), spread(-40, 2))),
    ("log", mpmath.log, (2.0, 0.5, 5e-324, 1.0000000001, 1e308), (spread(-1000, 1000, False), within(0.5, 2))),
    ("log2", lambda x: mpmath.log(x) / mpmath.log(2), (8.0, 3.0, 5e-324), (spread(-1000, 1000, False), within(0.5, 2))),
    ("log10", mpmath.log10, (1000.0, 0.001, 2.0), (spread(-1000, 1000, False), within(0.5, 2))),
    ("log1p", mpmath.log1p, (1e-10, -0.99, 1.0), (spread(-40, 100, False), within(-0.9, 1))),
    ("cbrt", lambda x: mpmath.sign(x) * mpmath.cbrt(abs(x)), (27.0, -2.0, 5e-324), (spread(-1000, 1000),)),
    ("sin", widely(mpmath.sin), (1.0, 3.141592653589793, 1e22, -0.5), (within(-10, 10), spread(-20, 1000))),
    ("cos", widely(mpmath.cos), (1.0, 1.5707963267948966, 1e22, 1e-9), (within(-10, 10), spread(-20, 1000))),
    ("tan", widely(mpmath.tan), (0.7853981633974483, 1.5707963267948966, 1e22), (within(-10, 10), spread(-20, 1000))),
    ("asin", mpmath.asin, (1.0, -0.5, 0.9999999999999999), (within(-1, 1), spread(-30, 0))),
    ("acos", mpmath.acos, (-1.0, 0.5, 0.9999999999999999), (within(-1, 1),)),
    ("atan", mpmath.atan, (1.0, -1e10, 0.0078125), (spread(-30, 60), within(-2, 2))),
    ("sinh", mpmath.sinh, (1.0, 710.25, -1e-5), (within(-700, 700), within(-2, 2))),
    ("cosh", mpmath.cosh, (1.0, -710.25), (within(-700, 700), within(-2, 2))),
    ("tanh", mpmath.tanh, (1.0, 18.5, -1e-5), (within(-19, 19), within(-1, 1))),
    ("asinh", mpmath.asinh, (1.0, -1e300, 1e-5), (spread(-30, 900), within(-2, 2))),
    ("acosh", mpmath.acosh, (1.0000000000000002, 2.0, 1e300), (within(1, 3), within(1, 1000))),
    ("atanh", mpmath.atanh, (0.5, -0.9999999999999999, 1e-5), (within(-1, 1), spread(-30, 0))),
    ("erf", mpmath.erf, (0.5, 1.0, -5.5, 1e-5), (within(-5.5, 5.5), within(-1, 1))),
    ("erfc", mpmath.erfc, (0.5, 1.0, 26.5, -3.0), (within(-5, 26), within(-1, 1))),
    ("tgamma", mpmath.gamma, (5.0, 0.5, 171.5, -0.5, -170.5), (within(0, 171), within(-20, 0))),
    ("lgamma", lambda x: mpmath.log(abs(mpmath.gamma(x))), (3.0, 1.0001, 0.5, 100.0, -0.5), (within(0, 30), within(0.5, 3))),
)
BINARY = (
    ("pow", mpmath.power, ((2.0, 0.5), (10.0, 22.0), (1.0000001, 1e9), (3.0, -5.5)),
     ((spread(-20, 20, False), within(-30, 30)), (within(0.9, 1.1), within(-5000, 5000)))),
    ("atan2", mpmath.atan2, ((1.0, -1.0), (-1e-300, -1e-300), (3.0, 4.0)), ((spread(-5, 5), spread(-5, 5)),)),
    ("hypot", mpmath.hypot, ((3.0, 4.0), (1e300, 1e300), (5e-324, 5e-324)), ((spread(-5, 5), spread(-5, 5)),)),
    ("fmod", lambda x, y: x - y * (mpmath.floor(abs(x / y)) * mpmath.sign(x) * mpmath.sign(y)),
     ((5.5, 2.0), (-1e20, 3.0), (1e-300, 7.0)), ((spread(0, 60), spread(-5, 5)),)),
)


def vectors(each: int) -> list[str]:
    """Rows of a function's number, its arguments and its correctly rounded result, `each` drawn at random."""
    r = random.Random(20261223)
    out = []
    for number, (name, f, chosen, draws) in enumerate(UNARY + BINARY):
        rows_ = [a if isinstance(a, tuple) else (a,) for a in chosen]
        for i in range(each):
            draw = draws[i % len(draws)]
            rows_.append((draw[0](r), draw[1](r)) if isinstance(draw, tuple) else (draw(r),))
        for a in rows_:
            got = nearest(f(*(mpf(x) for x in a)))
            second = bits(a[1]) if len(a) > 1 else 0
            out.append((number, name, bits(a[0]), second, bits(got)))
    return out


def for_c() -> list[str]:
    names = [n for n, *_ in UNARY + BINARY]
    out = ["/* " + ", ".join(f"{i} {n}" for i, n in enumerate(names)) + " */"]
    out += [f"{{ {n}, 0x{a:016x}u, 0x{b:016x}u, 0x{v:016x}u }}," for n, _, a, b, v in vectors(36)]
    return out


def for_target() -> list[str]:
    rows_ = vectors(4)
    out = [f"static ROWS: [[u64; 4]; {len(rows_)}] = ["]
    out += [f"    [{n}, 0x{a:016x}, 0x{b:016x}, 0x{v:016x}]," for n, _, a, b, v in rows_] + ["];"]
    return out


def between(path: Path, lines: list[str]) -> tuple[str, str]:
    """The file as it is, and with `lines` between its markers."""
    old = path.read_text()
    head, rest = old.split(BEGIN + "\n", 1)
    _, tail = rest.split(END, 1)
    return old, head + BEGIN + "\n" + "\n".join(lines) + "\n" + END + tail


def main() -> int:
    parser = argparse.ArgumentParser(description="The mathematics library's tables and test values.")
    parser.add_argument("--check", action="store_true", help="compare with the files instead of writing them")
    args = parser.parse_args()
    stale = 0
    for path, lines in ((MATH, tables()), (VECTORS, for_c()), (TARGET, for_target())):
        old, new = between(path, lines)
        if re.sub(r"\s+", "", old) == re.sub(r"\s+", "", new):  # ceesafec fmt breaks the lines where it likes
            continue
        stale += 1
        print(f"libm-tables: {'differs' if args.check else 'wrote'}: {path.relative_to(ROOT)}")
        if not args.check:
            path.write_text(new)
    return 1 if args.check and stale else 0


if __name__ == "__main__":
    sys.exit(main())
