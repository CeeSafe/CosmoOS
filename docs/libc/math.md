# libc: mathematics, and doubles as text

`<math.h>` is `libc/src/math.cee`; printf's `%f`, `%e`, `%g` and `%a`, and
`strtod`, `strtof` and `atof`, are `libc/src/fpconv.cee`. Both are CeeSafe and
part of `libc.a`: there is no `libm.a` to name, and `-lm` has nothing to add.

## What there is

All of C11's `<math.h>` for `double` and `float`, and `lgamma_r`, `signgam` and
the `M_` constants of POSIX. There is no `long double`: its format differs
between the two processors, and nothing here needs it. Also absent: the Bessel
functions, `<complex.h>`, `<fenv.h>` and `<tgmath.h>` (backlog USR-16).

## How right the results are

A result is the double nearest the true value, but for a few arguments in ten
thousand, where it may be the one next to it: never more than 0.51 units in the
last place off in the measurements below. `fma`, `fmod`, `remainder`, `remquo`,
`sqrt`, the roundings and the functions on a number's parts are exact. A `float`
function is the double's result rounded.

The results are the same on both processors, bit for bit, since each is made of
additions, multiplications, divisions and square roots alone, each rounded as
IEEE 754 has it, in the order written: the two files are compiled with
`-ffp-contract=off` and `-fno-builtin`. Only which NaN a NaN is depends on the
processor.

The rounding mode is the default one. The functions read no mode and assume to
nearest.

Errors are `errno`'s (`math_errhandling` is `MATH_ERRNO`): `EDOM` outside the
domain, with a NaN; `ERANGE` at a pole, for an overflow, and for a result below
the normal numbers. The special values are C11 annex F's.

## How they work

**Pairs.** A value is held as the sum of two doubles, some 100 bits, and
rounded once at the end. The sum and the product of two doubles are exact as
pairs (Knuth's and Dekker's ways). Nothing asks for a fused multiply-add, which
the x86-64 baseline lacks.

**A table and a series.** Each function brings its argument near a place whose
value is in a table, as a pair, and a short series does the rest:

- `exp`: x = k ln2/64 + r, 2^(j/64) from the table.
- `log`: a 10-bit c near 1/m, so that m c - 1 is exact, and -ln c.
- `atan` and all its kin: the nearest 64th c to y/x, and the angle left,
  (y - c x) / (x + c y). `asin` and `acos` are the angle of the point
  (sqrt(1 - x^2), x), so they are as good near 1 as elsewhere.
- `sin`, `cos`, `tan`: x less the nearest quarter turn, to 106 bits. Up to 2^20
  pi/2 is subtracted in four parts; above, the 256 bits of 2/pi that matter for
  the exponent at hand are multiplied out (Payne and Hanek), so 1e300 is as
  exact as 1.
- `pow` is e^(y ln x), whose logarithm has 13 bits more than the largest y
  takes away.
- `erf` near 0 from its value and slope at the middle of each sixteenth;
  `erfc` from 1 on as e^(-x^2)/x times a function of 1/x^2 in a table of
  polynomials, so it keeps its digits down to 1e-308.
- `tgamma` and `lgamma`: Stirling's series from 16 on, a product of steps below,
  and near 1 and 2, where `lgamma` is 0, its own series there. Below 0,
  the reflection.

**A first try.** For the functions used most the pairs are nearly always more
than is needed. So those begin with one double and a correction, whose error has
a bound, and only where the two ends of the bound round differently do the pairs
decide. The result is the same either way.

**Text.** A double is a whole number times a power of two, so it has an exact
decimal expansion of at most 767 digits. Printing works all of it out in whole
numbers and rounds once, a tie to the even digit; every digit asked for is
right, however many. Reading takes the digits and the power of ten as whole
numbers, divides to 64 bits and rounds once, for `strtof` straight to a float. A
double printed with 17 digits reads back as itself.

## Measured

`tools/libm-tables.py` makes the tables, and the test values, with mpmath at 240
bits. The largest error against it, in units in the last place, over 2,500 to
8,000 arguments for each function and range (2026-12-23): 0.5003 or less for
all, but `erfc` 0.508.

The first try was held against the pairs alone on 18 million arguments for each
of its thirteen functions, with no difference.

Time on the development machine (x86-64, `-O2`): `sqrt` 3 ns; `exp`, `log`,
`sin` and `cos` 23 to 32 ns; `atan`, `cbrt`, `pow` and `tan` 56 to 112 ns;
`tgamma` 0.5 us. glibc takes a fifth of that or less for most: its own are tuned
in assembly or for the processor's fused multiply-add. It is what a program that
computes for hours would miss first (USR-16).

## Changing it

Run `python3 tools/libm-tables.py --check` after touching a table's format (it
needs mpmath), and `make host-test`. `out/x86_64-debug/host/test_math 1000000`
runs the comparison with the host's library for a few minutes instead of a
second. A change that alters any result changes the digest that `test_math` and
`mathtest` share, and both must be given the new one, on purpose.
