/*
 * test_math.c - Host test of the C library's <math.h> and float conversions (docs/libc/math.md), under names of their
 * own (tests/host/math/names.h) beside the host's:
 *
 *   - rows of arguments with the double nearest the true result (tools/libm-tables.py, 240 bits): within one place,
 *     and hardly ever that;
 *   - every function whose result is exact, and the special values of the others, against the host's library, for as
 *     many arguments as the time allows; and that library's own answer within a few places everywhere;
 *   - printf's and strtod's text against the host's, digit for digit;
 *   - the digest the target's own test (userland/tests/mathtest.cee) must arrive at as well.
 */

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures;

#define FAIL(...)                  \
    do {                           \
        if (g_failures++ < 40) {   \
            printf("  FAIL ");     \
            printf(__VA_ARGS__);   \
            printf("\n");          \
        }                          \
    } while (0)
#define CHECK(c)                                        \
    do {                                                \
        if (!(c))                                       \
            FAIL("%s:%d: %s", __FILE__, __LINE__, #c);  \
    } while (0)

/* Rounded once, exactly: the host's results are ours, bit for bit. */
#define EXACT1(X) X(floor) X(ceil) X(trunc) X(round) X(rint) X(nearbyint) X(fabs) X(sqrt)
#define EXACT2(X) X(fmod) X(copysign) X(nextafter)
/* The host's to a few places, and the same special values. */
#define CLOSE1(X)                                                                                                   \
    X(exp) X(exp2) X(expm1) X(log) X(log2) X(log10) X(log1p) X(cbrt) X(sin) X(cos) X(tan) X(asin) X(acos) X(atan)   \
    X(sinh) X(cosh) X(tanh) X(asinh) X(acosh) X(atanh) X(erf) X(erfc) X(tgamma) X(lgamma)
#define CLOSE2(X) X(pow) X(atan2) X(hypot)

#define DECLARE1(n) double c_##n(double); float c_##n##f(float);
#define DECLARE2(n) double c_##n(double, double); float c_##n##f(float, float);
EXACT1(DECLARE1) CLOSE1(DECLARE1) DECLARE1(logb)
EXACT2(DECLARE2) CLOSE2(DECLARE2) DECLARE2(remainder) DECLARE2(fmax) DECLARE2(fmin) DECLARE2(fdim)
double c_fma(double, double, double), c_remquo(double, double, int *), c_frexp(double, int *), c_modf(double, double *);
double c_ldexp(double, int), c_scalbn(double, int), c_scalbln(double, long), c_lgamma_r(double, int *), c_nan(const char *);
float c_fmaf(float, float, float), c_modff(float, float *), c_scalbnf(float, int), c_remquof(float, float, int *);
float c_frexpf(float, int *), c_nanf(const char *), c_lgammaf_r(float, int *), c_ldexpf(float, int), c_scalblnf(float, long);
int c_ilogb(double), c_ilogbf(float);
long c_lrint(double), c_lround(double), c_lrintf(float), c_lroundf(float);
long long c_llrint(double), c_llround(double), c_llrintf(float), c_llroundf(float);
extern int c_signgam;
double c_strtod(const char *, char **), c_atof(const char *);
float c_strtof(const char *, char **);
size_t cosmo_fp_format(char *buf, size_t room, double v, int conv, int prec, unsigned flags, int *at, int *zeros);

static uint64_t g_seed = 88172645463325252u;

static uint64_t next(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 7;
    g_seed ^= g_seed << 17;
    return g_seed;
}

static double of_bits(uint64_t u)
{
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static uint64_t bits(double d)
{
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static uint32_t bitsf(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static int same(double a, double b) { return (isnan(a) && isnan(b)) || bits(a) == bits(b); }
static int samef(float a, float b) { return (isnan(a) && isnan(b)) || bitsf(a) == bitsf(b); }

/* Within `most` places, and never across zero. */
static int near(double a, double b, int64_t most)
{
    if (same(a, b))
        return 1;
    if (isnan(a) || isnan(b) || signbit(a) != signbit(b))
        return 0;
    int64_t d = (int64_t)(bits(a) - bits(b));
    return d >= -most && d <= most;
}

static int nearf(float a, float b, int32_t most)
{
    if (samef(a, b))
        return 1;
    if (isnan(a) || isnan(b) || signbit(a) != signbit(b))
        return 0;
    int32_t d = (int32_t)(bitsf(a) - bitsf(b));
    return d >= -most && d <= most;
}

/* --- known results --- */

typedef struct {
    int which;
    uint64_t x, y, result;
} row;

static const row ROWS[] = {
#include "math/vectors.h"
};

static double call(int which, double x, double y)
{
#define ONE(n) c_##n,
    static double (*const one[])(double) = { CLOSE1(ONE) };
    static double (*const two[])(double, double) = { CLOSE2(ONE) c_fmod };
    return which < 24 ? one[which](x) : two[which - 24](x, y);
}

static void test_rows(void)
{
    size_t n = sizeof(ROWS) / sizeof(ROWS[0]), off = 0;
    for (size_t i = 0; i < n; i++) {
        const row *r = &ROWS[i];
        double got = call(r->which, of_bits(r->x), of_bits(r->y)), want = of_bits(r->result);
        if (!near(got, want, 1))
            FAIL("row %zu, function %d of %a, %a: %a, not %a", i, r->which, of_bits(r->x), of_bits(r->y), got, want);
        off += !same(got, want);
    }
    CHECK(n > 1000 && off <= n / 200);
}

/* --- against the host --- */

static const double SPECIAL[] = {
    0.0, -0.0, 1, -1, 0.5, -0.5, 1.5, -1.5, 2, -2, 3, -3, 2.5, INFINITY, -INFINITY, NAN, 5e-324, -5e-324,
    2.2250738585072014e-308, 2.225073858507201e-308, 1.7976931348623157e308, -1.7976931348623157e308, 1e-10, 1e10,
    4503599627370497.5, 9007199254740993.0, -4503599627370495.5, 1e300, 1e-300, 710, -746, 0.49999999999999994,
    -0.9999999999999999, 1024, -1075, 170, 172, -170.5, -171, 33, 27, -27, 1e18, 9.3e18, 2147483648.5,
    1.0000000000000002, 3.4028234663852886e38, 1.401298464324817e-45, 3.5e38, 1e-46, 1.0e306, 1048577.0,
};
#define SPECIALS (sizeof(SPECIAL) / sizeof(SPECIAL[0]))

static double any(void)
{
    uint64_t u = next(), n = next();
    switch (n % 7) {
    case 0: return SPECIAL[u % SPECIALS];
    case 1: return isnan(of_bits(u)) ? 1.0 : of_bits(u);   /* a signalling NaN is nobody's argument */
    case 2: return of_bits((u & 0x800fffffffffffffu) | ((1023 - 60 + n / 7 % 120) << 52));
    case 3: return (double)((int64_t)(u % 2001) - 1000) / (double)(1 << (n / 7 % 6));
    case 4: return of_bits((u & 0x8000ffffffffffffu) | (n / 7 % 4) << 52);
    case 5: return of_bits((u << (n / 7 % 52) & 0x000fffffffffffffu) | ((1020 + u % 6) << 52) | u << 63);
    default: return (double)(float)of_bits((u & 0x800fffffffffffffu) | ((1023 - 150 + n / 7 % 277) << 52));
    }
}

/* What C leaves to the library (errno, an inexact result's last places, how %a looks) is held to glibc's alone; the
 * rest is the same on every host. */
#if defined(__GLIBC__)
#define HOST_GLIBC 1
#else
#define HOST_GLIBC 0
#endif

static void against_host(long rounds)
{
#define E1(n)                                                                                                   \
    if (!same(n(x), c_##n(x))) FAIL(#n "(%a): %a, not %a", x, c_##n(x), n(x));                                  \
    if (!samef(n##f(xf), c_##n##f(xf))) FAIL(#n "f(%a): %a, not %a", xf, c_##n##f(xf), n##f(xf));
#define E2(n)                                                                                                   \
    if (!same(n(x, y), c_##n(x, y))) FAIL(#n "(%a, %a): %a, not %a", x, y, c_##n(x, y), n(x, y));               \
    if (!samef(n##f(xf, yf), c_##n##f(xf, yf)))                                                                 \
        FAIL(#n "f(%a, %a): %a, not %a", xf, yf, c_##n##f(xf, yf), n##f(xf, yf));
#define N1(n) {                                                                                                 \
    errno = 0; double w = n(x); int we = errno; errno = 0; double g = c_##n(x); int ge = errno;                 \
    if (!near(w, g, 8)) FAIL(#n "(%a): %a, not %a", x, g, w);                                                   \
    if (HOST_GLIBC && we != ge && !(fabs(w) < 2.3e-308)) FAIL(#n "(%a): errno %d, not %d", x, ge, we);       \
    if (!nearf(n##f(xf), c_##n##f(xf), 8)) FAIL(#n "f(%a): %a, not %a", xf, c_##n##f(xf), n##f(xf)); }
#define N2(n) {                                                                                                 \
    errno = 0; double w = n(x, y); int we = errno; errno = 0; double g = c_##n(x, y); int ge = errno;           \
    if (!near(w, g, 8)) FAIL(#n "(%a, %a): %a, not %a", x, y, g, w);                                            \
    if (HOST_GLIBC && we != ge && !(fabs(w) < 2.3e-308)) FAIL(#n "(%a, %a): errno %d, not %d", x, y, ge, we); \
    if (!nearf(n##f(xf, yf), c_##n##f(xf, yf), 8)) FAIL(#n "f(%a, %a)", xf, yf); }
    for (long i = 0; i < rounds; i++) {
        int pairs = i < (long)(SPECIALS * SPECIALS);
        double x = pairs ? SPECIAL[i % (long)SPECIALS] : any(), y = pairs ? SPECIAL[i / (long)SPECIALS] : any(), z = any();
        if (next() % 3 == 0) {   /* what an fma that rounds twice gets wrong */
            z = nextafter(-x * y, next() % 2 ? INFINITY : -INFINITY);
            z = next() % 2 ? z : z * 0.5;
        }
        float xf = (float)x, yf = (float)y, zf = (float)z;
        EXACT1(E1) EXACT2(E2)
        if (HOST_GLIBC && (i % 4 == 0 || pairs)) {
            CLOSE1(N1) CLOSE2(N2)
        }
        if (!same(fma(x, y, z), c_fma(x, y, z)))
            FAIL("fma(%a, %a, %a): %a, not %a", x, y, z, c_fma(x, y, z), fma(x, y, z));
        if (!samef(fmaf(xf, yf, zf), c_fmaf(xf, yf, zf)))
            FAIL("fmaf(%a, %a, %a)", xf, yf, zf);
        /* Which zero a remainder of 0, or the larger of 0 and -0, is: hosts differ, and C has the argument's sign. */
        int q = 0, r = 0;
        double hr = remquo(x, y, &q), cr = c_remquo(x, y, &r);
        if (!(same(hr, cr) || hr == cr) || (abs(q) & 7) != (abs(r) & 7) || !same(cr, c_remainder(x, y)))
            FAIL("remquo(%a, %a): %a %d, not %a %d", x, y, cr, r, hr, q);
        if (c_fmax(x, y) != fmax(x, y) && !(isnan(x) && isnan(y)))
            FAIL("fmax(%a, %a)", x, y);
        if (c_fmin(x, y) != fmin(x, y) && !(isnan(x) && isnan(y)))
            FAIL("fmin(%a, %a)", x, y);
        CHECK(same(c_fdim(x, y), fdim(x, y)) && same(c_logb(x), logb(x)) && samef(c_logbf(xf), logbf(xf)));
        double hw, cw;
        CHECK(same(modf(x, &hw), c_modf(x, &cw)) && same(hw, cw));
        CHECK(same(frexp(x, &q), c_frexp(x, &r)) && (q == r || !isfinite(x)));
        int n = (int)(next() % 5000) - 2500;
        n = next() % 3 ? n / 20 : n;
        CHECK(same(scalbn(x, n), c_scalbn(x, n)) && same(ldexp(x, n), c_ldexp(x, n)) && same(scalbn(x, n), c_scalbln(x, n)));
        CHECK(samef(scalbnf(xf, n), c_scalbnf(xf, n)));
        if (isfinite(x) && x != 0)
            CHECK(ilogb(x) == c_ilogb(x));
        if (fabs(x) < 9e18)
            CHECK(lrint(x) == c_lrint(x) && lround(x) == c_lround(x) && llrint(x) == c_llrint(x) && llround(x) == c_llround(x));
        if (fabsf(xf) < 9e18f)
            CHECK(lrintf(xf) == c_lrintf(xf) && lroundf(xf) == c_lroundf(xf));
    }
}

static void test_edges(void)
{
    int sign;
    CHECK(c_lgamma_r(-0.5, &sign) > 1.26 && sign == -1);
    CHECK(c_lgamma_r(-1.5, &sign) > 0.86 && sign == 1);
    CHECK(c_lgammaf_r(-0.5f, &sign) > 1.26f && sign == -1);
    c_lgamma(-2.5);
    CHECK(c_signgam == -1);
    c_lgamma(4.0);
    CHECK(c_signgam == 1);
    CHECK(isnan(c_nan("")) && isnan(c_nanf("")));
    CHECK(bits(c_fmax(-0.0, 0.0)) == 0 && bits(c_fmin(0.0, -0.0)) == 1ull << 63);
    CHECK(c_ilogb(0.0) == -2147483647 - 1 && c_ilogb(INFINITY) == 2147483647 && c_ilogbf(8.0f) == 3);
    errno = 0;
    CHECK(isinf(c_exp(1000.0)) && errno == ERANGE);
    errno = 0;
    CHECK(isnan(c_sqrt(-1.0)) && errno == EDOM);
    errno = 0;
    CHECK(c_log(0.0) == -INFINITY && errno == ERANGE);
    errno = 0;
    CHECK(isnan(c_acosf(1.5f)) && errno == EDOM);
    CHECK(c_llrintf(2.5f) == 2 && c_llroundf(2.5f) == 3 && c_ldexpf(1.0f, 3) == 8.0f && c_scalblnf(1.0f, -2) == 0.25f);
    int e;
    CHECK(c_frexpf(8.0f, &e) == 0.5f && e == 4 && c_remquof(7.0f, 2.0f, &e) == -1.0f && e == 4);
    float whole;
    CHECK(c_modff(-2.5f, &whole) == -0.5f && whole == -2.0f);
}

/* --- text --- */

static double printable(void)
{
    uint64_t u = next(), n = next();
    switch (n % 4) {
    case 0: return of_bits(u);
    case 1: return of_bits((u & 0x800fffffffffffffu) | (n / 4 % 2047) << 52);
    case 2: return (double)(int64_t)(u % 2000000) / (double)(1 << (n / 4 % 20));
    default: return (double)(u % 100000) / pow(10, (double)(n / 4 % 8));
    }
}

static void test_printing(long rounds)
{
    static char want[3200], got[3200], text[3200], format[24];
    for (long i = 0; i < rounds; i++) {
        double d = printable();
        char conv = "fega"[next() % 4];
        int prec = next() % 50 ? (int)(next() % 26) - 1 : (int)(next() % 1200);
        unsigned flags = (unsigned)(next() % 16);
        /* How a NaN's sign and a subnormal's %a look is the library's to say. */
        if (isnan(d) || (conv == 'a' && (!HOST_GLIBC || (fabs(d) < 2.3e-308 && d != 0))))
            continue;
        int n = sprintf(format, "%%%s%s%s", flags & 1 ? "#" : "", flags & 2 ? "+" : "", flags & 4 ? " " : "");
        if (prec >= 0)
            n += sprintf(format + n, ".%d", prec);
        format[n] = (char)(flags & 8 ? conv - 32 : conv);
        format[n + 1] = '\0';
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
        snprintf(want, sizeof(want), format, d);
#pragma clang diagnostic pop
        int at, zeros;
        size_t m = cosmo_fp_format(got, 1400, d, conv, prec, flags, &at, &zeros);
        memcpy(text, got, (size_t)at);
        memset(text + at, '0', (size_t)zeros);
        memcpy(text + at + zeros, got + at, m - (size_t)at);
        text[m + (size_t)zeros] = '\0';
        if (strcmp(want, text) != 0)
            FAIL("%s of %a: %.200s, not %.200s", format, d, text, want);
    }
}

static void read_both(const char *s)
{
    char *he, *ce;
    errno = 0;
    double h = strtod(s, &he);
    int hn = errno;
    errno = 0;
    double c = c_strtod(s, &ce);
    if (!same(h, c) || he != ce || (HOST_GLIBC && hn != errno))
        FAIL("strtod(\"%.100s\"): %a, %ld long, errno %d, not %a, %ld, %d", s, c, (long)(ce - s), errno, h, (long)(he - s), hn);
    errno = 0;
    float hf = strtof(s, &he);
    hn = errno;
    errno = 0;
    float cf = c_strtof(s, &ce);
    if (!samef(hf, cf) || he != ce || (HOST_GLIBC && hn != errno))
        FAIL("strtof(\"%.100s\"): %a, errno %d, not %a, %d", s, cf, errno, hf, hn);
}

static void test_reading(long rounds)
{
    static const char *const text[] = {
        "", "  ", "+", "-.", "1e", "1e+", "0x", "0x.", "0x.8", "0x1p", "0x1.8p+2z", "inf", "-INFINITY!", "infinit", "nan",
        "nan(12_a)", "nan(1", "NaN()x", ".5", "5.", "1.2.3", "00012.50", "0e999999999999", "1e999999999999",
        "-1e-999999999999", "\t\n 7", "1e310", "0.000000000000000000000000000000000000001e39",
        "2.4703282292062327e-324", "2.4703282292062328e-324", "1.7976931348623158e308", "1.7976931348623159e308",
        "3.4028235677973366e38", "3.4028235677973365e38", "0x1.fffffffffffff8p1023", "0x1.fffffffffffff7ffffffffp1023",
        "0x0.0000000000001p-1022", "0x.00000000000000000000000000000001p0", "9007199254740993", "9007199254740992.99999999",
    };
    for (size_t i = 0; i < sizeof(text) / sizeof(text[0]); i++)
        read_both(text[i]);
    static char long_text[1800];
    for (long i = 0; i < rounds; i++) {
        double d = printable();
        float f = (float)d;
        switch (next() % 4) {
        case 0: snprintf(long_text, sizeof(long_text), "%.*g", (int)(next() % 25) + 1, d); break;
        case 1: snprintf(long_text, sizeof(long_text), "%a", d); break;
        case 2: snprintf(long_text, sizeof(long_text), "%.*e", (int)(next() % 60) + 5,   /* halfway between two floats */
                         ((double)f + (double)nextafterf(f, INFINITY)) / 2); break;
        default: {   /* a double in full, and a little more than one: hundreds of digits */
            uint64_t m = next() >> 12;
            int e = (int)(next() % 900);
            int n = snprintf(long_text, sizeof(long_text), "%.1100g", ldexp((double)(m | 1ull << 51), -e));
            if (strpbrk(long_text, ".e") == NULL)
                snprintf(long_text + n, sizeof(long_text) - (size_t)n, ".5");
            if (next() % 2)
                strcat(long_text, next() % 2 ? "0000001" : "");
            break;
        }
        }
        if (next() % 10 == 0)
            strcat(long_text, "e5x");
        read_both(long_text);
    }
    CHECK(c_atof(" -2.5x") == -2.5);
}

/* --- the target's digest (userland/tests/mathtest.cee) --- */

#define MATH_DIGEST 0x2e8336e683d956bfu

static uint64_t mixed(uint64_t h, double v)
{
    uint64_t u = isnan(v) ? 0x7ff8000000000000u : bits(v);
    return ((h ^ u) * 0x100000001b3u) ^ h >> 29;
}

static void test_digest(void)
{
    uint64_t h = 0xcbf29ce484222325u;
    g_seed = 88172645463325252u;
    for (int i = 0; i < 400; i++) {
        double z = of_bits(next());
        uint64_t s = next();
        double x = of_bits((s & 0x800fffffffffffffu) | (1012 + (s >> 52 & 15)) << 52);
        s = next();
        double y = of_bits((s & 0x800fffffffffffffu) | (1020 + (s >> 53 & 7)) << 52);
        for (int f = 0; f < 28; f++)
            h = mixed(h, call(f, i % 4 == 3 ? z : x, y));
        h = mixed(h, c_fma(x, y, z));
        h = mixed(h, (double)c_sinf((float)x));
        h = mixed(h, (double)c_expf((float)y));
        h = mixed(h, (double)c_powf((float)fabs(x), (float)y));
        h = mixed(h, (double)c_atan2f((float)y, (float)x));
    }
    if (h != MATH_DIGEST)
        FAIL("the digest is 0x%016llx, which mathtest.cee's DIGEST and this file's MATH_DIGEST must be", (unsigned long long)h);
}

int main(int argc, char **argv)
{
    long rounds = argc > 1 ? atol(argv[1]) : 20000;   /* more by hand: a million is a few minutes */
    test_digest();
    test_rows();
    test_edges();
    against_host(rounds);
    test_printing(rounds);
    test_reading(rounds);
    if (g_failures) {
        printf("math                          FAIL (%d)\n", g_failures);
        return 1;
    }
    printf("math                          ok\n");
    return 0;
}
