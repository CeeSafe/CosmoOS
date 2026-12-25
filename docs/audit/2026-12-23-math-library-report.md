# The native C library's mathematics (2026-12-23)

The native C library had no `<math.h>` and no `strtod`, so no native program could
take a square root or read "1.5". `Todo.md` had the plan, and the roadmap asks for it
in CeeSafe. printf's `%f`, `%e` and `%g` scaled and divided in doubles, and said that
their last digit was not to be relied on.

## What changed

- **`<math.h>`** (`libc/src/math.cee`): C11's functions for `double` and `float`, and
  POSIX's `lgamma_r`, `signgam` and constants. All that ThorVG's core and its optional
  parts import is there (`Todo.md`'s table).
- **Text** (`libc/src/fpconv.cee`): `strtod`, `strtof`, `atof` and `%a`, new; `%f`,
  `%e` and `%g`, every digit right and at any precision. That code left `printf.c`,
  which is 190 lines shorter.
- **CeeSafe's runtime is in `libc.a`**, with the panic hook, so a program with a
  CeeSafe part no longer has to be listed to be linked with them.
- **`EDOM`**, which `<errno.h>` lacked.

[docs/libc/math.md](../libc/math.md) has how it works and what was measured.

## Decisions

- **Written anew, not a port.** `Todo.md` proposed musl's C. The roadmap's rule asks
  for CeeSafe, and working in pairs of doubles throughout let one small set of parts
  serve every function and give nearly always the nearest double. The price is speed:
  glibc is some five times as fast.
- **The same bits everywhere** (libc L11), so one digest checks both processors, and
  what is computed on one can be compared with the other. A fused multiply-add on
  AArch64 would be faster and is not used.
- **`errno`, not the exception flags** (`math_errhandling`): there is no `<fenv.h>` to
  read those with.
- **`%.0f` of 2.5 is 2.** It was 3. C has the tie go to the even digit, as the
  rounding mode does.
- **`%f` of 1e30 is its 31 digits.** It was printed in exponent form, since the old
  code could not.

## Tests

- `test_math` on the host and `mathtest` in every boot test
  ([docs/libc/testing.md](../libc/testing.md)); `test_libc`'s cases for the layout.
- By hand, once: 7 million arguments against glibc for the exact functions and 1.6
  million for the others, and 18 million for the first try against the pairs.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 275.7 s. ARM64 499.1 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower: with the usual ones the boot was cut off after 380 s, and `munmap-race` took 9.5 s of its 8. CI has the usual limits.
- `make host-test` passes.
- The analyser has nothing new to say on either architecture.

## Gaps

- No `long double`, `<complex.h>`, `<fenv.h>`, `<tgmath.h>` or Bessel functions, and
  the speed (USR-16).
- `lgamma` for an argument below 0 loses digits next to one of its zeros there, as
  every library's does: it is within 2^-60 of the true value, which may itself be
  small.
