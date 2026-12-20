# Todo: libm for CosmoOS

Status: not started (2026-10-06). Blocks the ClayWind/ThorVG desktop port
(`~/dev/ClayWind/docs/RENDERER_RESEARCH.md`) and, later, any Mesa port.

## Why

CosmoOS's libc has no `<math.h>` (libc/README.md, docs/libc/invariants.md L310). The
desktop renderer we chose, ThorVG (C++ core, C API) plus ClayWind's
`backends/thorvg_backend.c`, cannot link without one. Checked against the real ThorVG 1.1.2
library: it imports these libm symbols.

| Needed by ThorVG core (cpu engine + TTF loader + C API) | Also imported by optional parts (Lottie expressions, extra loaders) |
|---|---|
| `sinf cosf tanf asinf acosf atanf atan2f` | `sinhf coshf tanhf asinhf acoshf atanhf` |
| `sqrtf powf expf logf log2f log10f cbrtf fmodf` | `expm1f log1pf remainderf nextafter` |
| `floorf ceilf roundf truncf fabsf fminf fmaxf` (clang usually inlines these, provide them anyway) | |

ClayWind's backend itself only adds `cosf sinf tanf fmaxf`. Everything is **float**; no
`long double` anywhere, which suits CosmoOS (no `long double` support).

## Plan

1. **Source: musl `src/math/`** (MIT, plain C, no OS dependencies). Take only the `*f.c` float
   files plus the `double` ones they depend on (`__cosdf.c`, `__sindf.c`, `__tandf.c`,
   `__rem_pio2f.c`, `__rem_pio2_large.c`, `__math_*.c`, `__expo2f.c`, `scalbnf.c`,
   `powf_data.c`, `exp2f_data.c`, `logf_data.c`, `log2f_data.c`). Skip all `*l.c`
   (long double) files. Alternative with the same shape: openlibm (FreeBSD msun).
2. **Headers:** add `libc/include/math.h` declaring the float set (and the double set we end up
   with), `HUGE_VALF`, `INFINITY`, `NAN`, `isnan/isinf/isfinite/signbit` as macros over
   `__builtin_*`, `FP_*` classification. musl's private `libm.h` goes under
   `libc/src/math/` (needs `FORCE_EVAL`, `fp_barrier`, `asuint/asfloat` helpers, `stdint.h`).
3. **Build:** new `libc/src/math/*.c` added to `LIBC_SRCS` in `libc/libc.mk` so they land in
   `libc.a` (no separate `libm.a`; keep `-lm` a no-op or provide an empty `libm.a` so ported
   build systems that pass `-lm` keep working). Compile with `USER_CFLAGS` (SSE2/NEON baseline
   is enough; musl's generic C paths need no asm). Watch `-fno-builtin` interplay: musl relies
   on exact IEEE evaluation, so no `-ffast-math`, and keep `-fno-asynchronous-unwind-tables`.
4. **Both arches:** x86_64 and aarch64 build from the same C sources; musl's arch-specific
   asm (`src/math/x86_64/`, `src/math/aarch64/`) is optional and can come later for speed.
5. **Docs:** update `libc/README.md` ("no libm" sentence) and `docs/libc/invariants.md` L310.
6. **Tests:** extend `tests/host/test_libc.c` with spot checks against known values
   (`sinf(1.0f)`, `powf(2,10)`, `atan2f(1,1)`, `cbrtf(27)`, `fmodf(5.5,2)`, `logf(expf(3))`),
   edge cases (`NAN`, `INFINITY`, `-0.0f`, denormals), and a cross-check of ~1e5 random inputs
   against the host libm with a 1-ulp tolerance (musl's float functions are <1 ulp).

## Acceptance

- `cosmo-clang` links a userland program that calls every function in the table above.
- `tests/host/test_libc.c` math checks pass on both targets.
- ThorVG's `tvg_probe` style test (see `~/dev/ClayWind/tests/thorvg_test.c`) can be
  cross-compiled once the C++ runtime exists; libm must not be the missing piece.

## Beyond libm (same ThorVG link check; track separately)

ThorVG 1.1.2 also imports symbols CosmoOS does not have yet. Not part of this todo, but they
gate the same port:

- **C++ runtime:** `operator new/delete`, static initializers, `std::atomic`, `<algorithm>`;
  build ThorVG with `-fno-exceptions -fno-rtti`. (The big one; libc++ or libstdc++ built
  against our libc.)
- **`setjmp`/`longjmp`:** used by the optional JPEG/PNG loaders; build with `-Dloaders=ttf`
  to avoid, or add `setjmp.h` (small arch asm).
- **pthreads:** only with `-Dthreads=true`; build with `-Dthreads=false` first, later shim
  `pthread_create/self/setspecific` over `cosmo/thread.h`.
- **libc gaps:** `strtok_r`, `strcasecmp/strncasecmp`, `strdup`, `bsearch`, `rand`,
  `nextafter`; check each against `libc/src/string.c` and `stdlib.c`.
- Darwin-only imports (`_DefaultRuneLocale`, `__sincosf_stret`, `memset_pattern16`,
  `__chkstk_darwin`, OpenMP `__kmpc_*`) disappear on a non-Apple build with
  `-Dextra=` (no OpenMP).
