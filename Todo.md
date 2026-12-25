# Todo: libm for CosmoOS

Status: done (2026-12-23, `math-library`; docs/libc/math.md): `<math.h>` for `double` and `float` is in `libc.a`,
written in CeeSafe as the roadmap asks, not ported from musl as first planned here. The list of what else ThorVG
needs, at the end, is still open. It blocked the ClayWind/ThorVG desktop port
(`~/dev/ClayWind/docs/RENDERER_RESEARCH.md`) and would have blocked any Mesa port.

## Why

CosmoOS's libc had no `<math.h>`. The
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

## Beyond libm (same ThorVG link check; track separately)

ThorVG 1.1.2 also imports symbols CosmoOS does not have yet. They
were never part of this todo, but they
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
