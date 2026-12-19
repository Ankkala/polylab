/* Unit test for src/dmath.c. Standalone: returns nonzero on failure and prints a summary, including a
 * 64-bit FNV-1a hash of the result bits of a large fixed sweep of every normative function. The hash
 * must be identical on every platform and at every optimisation level.
 *
 *   test_dmath                 run all checks
 *   test_dmath --dump N [fn]   print "fn x y result" (hex bits) for N seeded random inputs per function,
 *                              for scripts/dmath_gen.py ulp (accuracy measurement against mpmath)
 *
 * The C library (floor, fmod, strtod, ...) appears here only as an independent reference. */
/* Input generation must not be contracted either (the inputs feed the cross-platform hash). */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("fp-contract=off") /* GCC ignores the standard pragma */
#else
#pragma STDC FP_CONTRACT OFF
#endif

#include "dmath.h"
#include "dmath_ref.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;

#define CHECK(cond, ...)                                                                          \
    do {                                                                                          \
        checks++;                                                                                 \
        if (!(cond)) {                                                                            \
            if (++failures <= 40) {                                                               \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);                                       \
                printf(__VA_ARGS__);                                                              \
                printf("\n");                                                                     \
            }                                                                                     \
        }                                                                                         \
    } while (0)

static uint64_t bits(double x)
{
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

static double from_bits(uint64_t u)
{
    double x;
    memcpy(&x, &u, sizeof x);
    return x;
}

static const uint64_t CANON_NAN = 0x7FF8000000000000ULL;
static int same(double a, double b) { return bits(a) == bits(b); }
#define HX(x) (unsigned long long)bits(x)

/* ---- input generation, shared by the hash sweep and --dump ------------------------------------- */

enum { F_SIND, F_COSD, F_TAND, F_ASIND, F_ACOSD, F_ATAND, F_ATAN2D, F_EXP, F_LOG, F_POW, F_HYPOT, F_COUNT };
static const char *const FN_NAME[F_COUNT] = {"sind", "cosd", "tand", "asind", "acosd", "atand",
                                             "atan2d", "exp", "log", "pow", "hypot"};

static double uni(dm_rng *r, double a, double b) { return a + (b - a) * dm_rng_unit(r); }
static double sgn(dm_rng *r) { return (dm_rng_next(r) & 1) ? -1.0 : 1.0; }
/* 2^k for -1022 <= k <= 1023, from bits. */
static double p2(int k) { return from_bits((uint64_t)(k + 1023) << 52); }
/* m * 2^e with e uniform in [lo, hi] (lo >= -1074) and m uniform in [1, 2). Only exact or IEEE-rounded
 * operations, so the inputs are the same everywhere (no libm in input generation). */
static double logu(dm_rng *r, int lo, int hi)
{
    int e = lo + (int)(dm_rng_next(r) % (uint64_t)(hi - lo + 1));
    double m = 1.0 + dm_rng_unit(r);
    if (e < -1022) return (m * 0x1p-1022) * p2(e + 1022);
    return m * p2(e);
}
/* Any finite double, uniform over bit patterns. */
static double any_finite(dm_rng *r)
{
    for (;;) {
        double x = from_bits(dm_rng_next(r));
        if (x == x && x - x == 0.0) return x;
    }
}

/* Every random draw is its own statement: the evaluation order of operands (sgn(r) * uni(r, ...)) is
 * unspecified in C, and the inputs must be identical for every compiler. */
static void gen(int fn, dm_rng *r, double *x, double *y)
{
    uint64_t k = dm_rng_next(r) % 8;
    double s = sgn(r), s2 = 0.0, v;
    *y = 0.0;
    switch (fn) {
    case F_SIND: case F_COSD: case F_TAND:
        if (k < 3) v = uni(r, 0, 45), s = 1.0;
        else if (k < 6) v = uni(r, 0, 720);
        else if (k < 7) v = (double)(int64_t)uni(r, 0, 100000) * 0.5; /* multiples of 1/2 */
        else v = logu(r, -60, 70);
        *x = s * v;
        break;
    case F_ASIND: case F_ACOSD:
        if (k < 5) *x = uni(r, -1, 1);
        else if (k < 7) v = logu(r, -53, -2), *x = s * (1.0 - v);
        else v = logu(r, -80, -1), *x = s * v;
        break;
    case F_ATAND:
        if (k < 4) *x = uni(r, -1, 1);
        else v = logu(r, -40, 60), *x = s * v;
        break;
    case F_ATAN2D: case F_HYPOT:
        v = logu(r, -20, 20);
        *x = s * v;
        s2 = sgn(r);
        v = (k < 6) ? logu(r, -20, 20) : (fn == F_HYPOT) ? logu(r, -1070, 1020) : logu(r, -1000, 1000);
        *y = s2 * v;
        break;
    case F_EXP:
        if (k < 3) *x = uni(r, -1, 1);
        else if (k < 7) *x = uni(r, -745.2, 709.8);
        else v = logu(r, -60, -1), *x = s * v;
        break;
    case F_LOG:
        if (k < 3) *x = uni(r, 0.5, 2);
        else if (k < 4) v = logu(r, -50, -4), *x = 1.0 + s * v;
        else *x = logu(r, -1074, 1023);
        break;
    default: /* F_POW */
        if (k < 4) {
            *x = logu(r, -10, 10);
            *y = uni(r, -20, 20);
        } else if (k < 7) { /* results across the whole exponent range */
            *x = logu(r, -12, 12);
            *y = uni(r, -740, 705) / dm_log(*x);
        } else {
            *x = -logu(r, -4, 4);
            *y = (double)(int)uni(r, -60, 60);
        }
        break;
    }
}

static double eval(int fn, double x, double y)
{
    switch (fn) {
    case F_SIND: return dm_sind(x);
    case F_COSD: return dm_cosd(x);
    case F_TAND: return dm_tand(x);
    case F_ASIND: return dm_asind(x);
    case F_ACOSD: return dm_acosd(x);
    case F_ATAND: return dm_atand(x);
    case F_ATAN2D: return dm_atan2d(x, y);
    case F_EXP: return dm_exp(x);
    case F_LOG: return dm_log(x);
    case F_POW: return dm_pow(x, y);
    default: return dm_hypot(x, y);
    }
}

/* ---- error against a double-double reference -------------------------------------------------- */

/* |res - (hi + lo)| in ulps of the exact value (whose binade is below hi's when hi is a power of two
 * and lo < 0 pulls it under). */
static double ulp_err(double res, double hi, double lo)
{
    int e;
    double u, d;
    if (hi == 0.0) return (res == 0.0) ? 0.0 : 1e9;
    frexp(hi, &e);
    u = ldexp(1.0, e - 53);
    if (fabs(hi) == ldexp(1.0, e - 1) && lo * hi < 0.0) u *= 0.5;
    if (u < 0x1p-1074) u = 0x1p-1074;
    d = (res - hi) - lo;
    return fabs(d) / u;
}

/* ---- tests ------------------------------------------------------------------------------------ */

static void test_exact_ops(void)
{
    static const double v[] = {0.0, -0.0, 0.3, -0.3, 0.5, -0.5, 1.5, -1.5, 2.5, -2.5, 0.49999999999999994,
                               -0.49999999999999994, 4503599627370495.5, -4503599627370495.5, 4503599627370497.0,
                               1e300, -1e300, 5e-324, -5e-324, 1.0, -1.0};
    dm_rng r;
    int i;
    for (i = 0; i < (int)(sizeof v / sizeof v[0]); i++) {
        double x = v[i];
        CHECK(same(dm_floor(x), floor(x)), "floor(%a) = %a", x, dm_floor(x));
        CHECK(same(dm_ceil(x), ceil(x)), "ceil(%a) = %a", x, dm_ceil(x));
        CHECK(same(dm_trunc(x), trunc(x)), "trunc(%a) = %a", x, dm_trunc(x));
        CHECK(same(dm_round(x), round(x)), "round(%a) = %a", x, dm_round(x));
    }
    CHECK(same(dm_round(0.49999999999999994), 0.0), "round just below 1/2");
    CHECK(same(dm_round(-2.5), -3.0) && same(dm_round(2.5), 3.0), "round half away from zero");
    CHECK(bits(dm_floor(NAN)) == CANON_NAN && bits(dm_round(-NAN)) == CANON_NAN, "NaN is canonical");
    CHECK(same(dm_floor(INFINITY), INFINITY) && same(dm_ceil(-INFINITY), -INFINITY), "floor/ceil inf");
    CHECK(same(dm_round(INFINITY), INFINITY), "round inf");
    CHECK(same(dm_fmod(-7.5, 2.0), -1.5) && same(dm_fmod(-4.0, 2.0), -0.0) && same(dm_fmod(7.5, -2.0), 1.5),
          "fmod signs");
    CHECK(same(dm_fmod(5.0, INFINITY), 5.0) && bits(dm_fmod(5.0, 0.0)) == CANON_NAN &&
              bits(dm_fmod(INFINITY, 2.0)) == CANON_NAN && bits(dm_fmod(1.0, NAN)) == CANON_NAN,
          "fmod special cases");
    CHECK(same(dm_fmod(1e300, 360.0), fmod(1e300, 360.0)) && same(dm_fmod(1e22, 360.0), 280.0), "fmod big");
    CHECK(same(dm_min(-0.0, 0.0), -0.0) && same(dm_min(0.0, -0.0), 0.0) && same(dm_max(0.0, -0.0), 0.0) &&
              same(dm_max(-0.0, 0.0), -0.0) && dm_min(1, 2) == 1 && dm_max(1, 2) == 2,
          "min/max order");
    CHECK(same(dm_abs(-0.0), 0.0) && dm_abs(-3.5) == 3.5 && bits(dm_abs(-NAN)) == CANON_NAN, "abs");
    CHECK(same(dm_sqrt(-0.0), -0.0) && bits(dm_sqrt(-1.0)) == CANON_NAN && dm_sqrt(2.0) == sqrt(2.0) &&
              same(dm_sqrt(INFINITY), INFINITY),
          "sqrt");

    dm_rng_seed(&r, 1);
    for (i = 0; i < 2000000; i++) {
        double x = any_finite(&r), y;
        int n = 0;
        if (i & 1) x = ldexp(x, -(int)(dm_rng_next(&r) % 1100)) ; /* bias towards small magnitudes */
        if (!same(dm_floor(x), floor(x)) || !same(dm_ceil(x), ceil(x)) || !same(dm_trunc(x), trunc(x)) ||
            !same(dm_round(x), round(x)))
            n++;
        y = any_finite(&r);
        if ((i & 3) == 0) y = ldexp(y, -(int)(dm_rng_next(&r) % 2000)); /* all magnitude ratios */
        if (y != 0.0 && !same(dm_fmod(x, y), fmod(x, y))) n++;
        CHECK(n == 0, "rounding/fmod mismatch at x=%a y=%a: fmod %a vs %a", x, y, dm_fmod(x, y), fmod(x, y));
        if (n) break;
    }
}

static void test_trig_exact(void)
{
    /* sin(30k) for k mod 12, exactly representable where rational. */
    static const double s30[12] = {0.0, 0.5, 0x1.bb67ae8584caap-1, 1.0, 0x1.bb67ae8584caap-1, 0.5,
                                   0.0, -0.5, -0x1.bb67ae8584caap-1, -1.0, -0x1.bb67ae8584caap-1, -0.5};
    const double r2 = 0x1.6a09e667f3bcdp-1; /* RN(sqrt(2)/2) */
    int k;
    for (k = -2400; k <= 2400; k++) {
        double x = 30.0 * k, s = s30[((k % 12) + 12) % 12], c = s30[((k + 3) % 12 + 12) % 12];
        double es = (s == 0.0) ? ((k < 0) ? -0.0 : 0.0) : s; /* zero: sign of the argument */
        double ec = (c == 0.0) ? 0.0 : c;                    /* cos zero: +0 */
        double ss, cc;
        CHECK(same(dm_sind(x), es), "sind(%g) = %a, want %a", x, dm_sind(x), es);
        CHECK(same(dm_cosd(x), ec), "cosd(%g) = %a, want %a", x, dm_cosd(x), ec);
        dm_sincosd(x, &ss, &cc);
        CHECK(same(ss, es) && same(cc, ec), "sincosd(%g)", x);
        if (k % 3 == 0) {
            double t = dm_tand(x);
            if ((k / 3) % 2 != 0) CHECK(bits(t) == CANON_NAN, "tand(%g) = %a, want NaN", x, t);
            else CHECK(same(t, (k < 0) ? -0.0 : 0.0), "tand(%g) = %a", x, t);
        }
    }
    for (k = -400; k <= 400; k++) {
        double x = 45.0 * k, q = (double)(((k % 8) + 8) % 8);
        if (k % 2 == 0) continue;
        CHECK(fabs(dm_sind(x)) == r2 && fabs(dm_cosd(x)) == r2, "sind/cosd(%g) = sqrt(2)/2", x);
        CHECK(fabs(dm_tand(x)) == 1.0, "tand(%g) = %a", x, dm_tand(x));
        CHECK((dm_sind(x) > 0) == (q < 4), "sind(%g) sign", x);
    }
    CHECK(same(dm_sind(-0.0), -0.0) && same(dm_sind(0.0), 0.0) && same(dm_sind(-180.0), -0.0) &&
              same(dm_sind(180.0), 0.0) && same(dm_cosd(90.0), 0.0) && same(dm_cosd(-90.0), 0.0) &&
              same(dm_cosd(270.0), 0.0),
          "signed zeros");
    CHECK(same(dm_tand(-0.0), -0.0) && same(dm_tand(180.0), 0.0) && same(dm_tand(-180.0), -0.0), "tand zeros");
    CHECK(bits(dm_sind(INFINITY)) == CANON_NAN && bits(dm_cosd(NAN)) == CANON_NAN &&
              bits(dm_tand(-INFINITY)) == CANON_NAN,
          "trig of non-finite");
    CHECK(same(dm_sind(1e22), dm_sind(280.0)) && dm_cosd(0x1p60 + 4096) == dm_cosd(dm_fmod(0x1p60 + 4096, 360.0)),
          "huge arguments reduce exactly");
    {
        double t = dm_tand(90.0 - 0x1p-46); /* the largest finite tangent below 90 */
        CHECK(t > 4e15 && t < 1e16 && t == -dm_tand(90.0 + 0x1p-46), "tand near 90 = %a", t);
    }
    /* Symmetries on exact grids: x = i/64 so that x + 360 m, 90 - x, 180 - x are all exact. */
    {
        dm_rng r;
        int i;
        dm_rng_seed(&r, 2);
        for (i = 0; i < 200000; i++) {
            double x = (double)(dm_rng_next(&r) % (360 * 64)) / 64.0;
            double m = 360.0 * (double)(dm_rng_next(&r) % 1000);
            double s = dm_sind(x), c = dm_cosd(x), ss, cc;
            int ok = same(dm_sind(x + m), s) && same(dm_cosd(x + m), c) && same(dm_sind(-x), -s) &&
                     same(dm_cosd(-x), c) && same(dm_sind(90.0 - x), (c == 0.0) ? dm_sind(90.0 - x) : c) &&
                     same(dm_sind(180.0 - x), (s == 0.0) ? dm_sind(180.0 - x) : s) &&
                     fabs(s) <= 1.0 && fabs(c) <= 1.0;
            dm_sincosd(x + m, &ss, &cc);
            ok = ok && same(ss, s) && same(cc, c);
            if (x != 90.0 && x != 270.0) ok = ok && same(dm_tand(x + m), dm_tand(x)) && same(dm_tand(-x), -dm_tand(x));
            CHECK(ok, "trig symmetry at x = %a (+%g)", x, m);
            if (!ok) break;
        }
    }
}

static void test_inverse_exact(void)
{
    CHECK(dm_asind(0.5) == 30.0 && dm_asind(-0.5) == -30.0 && dm_asind(1.0) == 90.0 && dm_asind(-1.0) == -90.0,
          "asind exact");
    CHECK(same(dm_asind(0.0), 0.0) && same(dm_asind(-0.0), -0.0), "asind zeros");
    CHECK(dm_acosd(0.5) == 60.0 && dm_acosd(-0.5) == 120.0 && dm_acosd(0.0) == 90.0 && dm_acosd(-0.0) == 90.0 &&
              same(dm_acosd(1.0), 0.0) && dm_acosd(-1.0) == 180.0,
          "acosd exact");
    CHECK(bits(dm_asind(1.0000000000000002)) == CANON_NAN && bits(dm_acosd(-2.0)) == CANON_NAN &&
              bits(dm_asind(NAN)) == CANON_NAN,
          "asind/acosd domain");
    CHECK(dm_atand(1.0) == 45.0 && dm_atand(-1.0) == -45.0 && dm_atand(INFINITY) == 90.0 &&
              dm_atand(-INFINITY) == -90.0 && same(dm_atand(-0.0), -0.0) && dm_atand(1e300) == 90.0,
          "atand exact");
    CHECK(dm_atan2d(1, 1) == 45.0 && dm_atan2d(1, -1) == 135.0 && dm_atan2d(-1, -1) == -135.0 &&
              dm_atan2d(-1, 1) == -45.0 && dm_atan2d(7e300, 7e300) == 45.0 && dm_atan2d(3e-310, -3e-310) == 135.0,
          "atan2d diagonals");
    CHECK(dm_atan2d(1, 0) == 90.0 && dm_atan2d(-1, 0) == -90.0 && dm_atan2d(1, -0.0) == 90.0 &&
              dm_atan2d(0, -1) == 180.0 && dm_atan2d(-0.0, -1) == 180.0 && same(dm_atan2d(0, 1), 0.0) &&
              same(dm_atan2d(-0.0, 1), -0.0) && same(dm_atan2d(0, 0), 0.0) && same(dm_atan2d(-0.0, -0.0), -0.0),
          "atan2d axes and zeros");
    CHECK(dm_atan2d(-1e-300, -1) == 180.0 && dm_atan2d(-1, -INFINITY) == 180.0 && dm_atan2d(1, -INFINITY) == 180.0,
          "atan2d never returns -180");
    CHECK(dm_atan2d(INFINITY, INFINITY) == 45.0 && dm_atan2d(-INFINITY, -INFINITY) == -135.0 &&
              dm_atan2d(INFINITY, 1) == 90.0 && same(dm_atan2d(-1, INFINITY), -0.0) &&
              bits(dm_atan2d(NAN, 1)) == CANON_NAN,
          "atan2d infinities");
    {
        double s3 = sqrt(3.0);
        CHECK(dm_atan2d(1, s3) == 30.0 && dm_atan2d(s3, 1) == 60.0 && dm_atan2d(-s3, -1) == -120.0,
              "atan2d at 30/60 (got %a %a)", dm_atan2d(1, s3), dm_atan2d(s3, 1));
    }
}

static void test_exp_log_pow_hypot(void)
{
    const double inf = INFINITY;
    CHECK(dm_exp(0.0) == 1.0 && dm_exp(-0.0) == 1.0 && same(dm_exp(-inf), 0.0) && dm_exp(inf) == inf &&
              bits(dm_exp(NAN)) == CANON_NAN && dm_exp(710.0) == inf && same(dm_exp(-746.0), 0.0) &&
              dm_exp(-745.0) == 0x1p-1074 && dm_exp(709.782712893384) < inf,
          "exp special");
    CHECK(same(dm_log(1.0), 0.0) && dm_log(0.0) == -inf && dm_log(-0.0) == -inf && bits(dm_log(-1.0)) == CANON_NAN &&
              dm_log(inf) == inf && bits(dm_log(-inf)) == CANON_NAN,
          "log special");
    CHECK(dm_log(2.0) == 0x1.62e42fefa39efp-1 && dm_log(0x1p-1074) == -0x1.74385446d71c3p+9, "log of powers of 2");
    /* pow: C99 Annex F special values */
    CHECK(dm_pow(NAN, 0.0) == 1.0 && dm_pow(1.0, NAN) == 1.0 && dm_pow(-1.0, inf) == 1.0 &&
              bits(dm_pow(NAN, 1.0)) == CANON_NAN && bits(dm_pow(2.0, NAN)) == CANON_NAN,
          "pow NaN cases");
    CHECK(dm_pow(0.0, -1.0) == inf && dm_pow(-0.0, -1.0) == -inf && dm_pow(-0.0, -2.0) == inf &&
              dm_pow(-0.0, -0.5) == inf && same(dm_pow(-0.0, 3.0), -0.0) && same(dm_pow(-0.0, 2.0), 0.0) &&
              same(dm_pow(0.0, 0.5), 0.0),
          "pow zero base");
    CHECK(dm_pow(2.0, inf) == inf && same(dm_pow(0.5, inf), 0.0) && same(dm_pow(2.0, -inf), 0.0) &&
              dm_pow(0.5, -inf) == inf && dm_pow(inf, 0.5) == inf && same(dm_pow(inf, -1.0), 0.0) &&
              dm_pow(-inf, 3.0) == -inf && dm_pow(-inf, 2.0) == inf && same(dm_pow(-inf, -3.0), -0.0) &&
              same(dm_pow(-inf, -2.0), 0.0),
          "pow infinities");
    CHECK(dm_pow(-2.0, 3.0) == -8.0 && dm_pow(-2.0, 2.0) == 4.0 && dm_pow(-2.0, -1.0) == -0.5 &&
              bits(dm_pow(-2.0, 0.5)) == CANON_NAN && dm_pow(-1.0, 0x1p70) == 1.0 && dm_pow(-1.0, 7.0) == -1.0 &&
              dm_pow(-2.0, 0x1p60) == inf && same(dm_pow(-0.5, 0x1p60), 0.0),
          "pow negative base");
    CHECK(dm_pow(2.0, 10.0) == 1024.0 && dm_pow(2.0, -1074.0) == 0x1p-1074 && dm_pow(2.0, 1023.0) == 0x1p1023 &&
              dm_pow(2.0, 1024.0) == inf && dm_pow(3.0, 2.0) == 9.0 && dm_pow(10.0, 15.0) == 1e15 &&
              dm_pow(10.0, 22.0) == 1e22 && dm_pow(4.0, 0.5) == 2.0 && dm_pow(9.0, 1.5) == 27.0 &&
              dm_pow(10.0, -3.0) == 0.001 && dm_pow(7.0, 3.0) == 343.0 && dm_pow(1.5, 2.0) == 2.25,
          "pow exact results");
    CHECK(dm_hypot(3, 4) == 5 && dm_hypot(-5, 12) == 13 && dm_hypot(inf, NAN) == inf && dm_hypot(NAN, -inf) == inf &&
              bits(dm_hypot(NAN, 1)) == CANON_NAN && dm_hypot(0, -0.0) == 0 && same(dm_hypot(-0.0, -0.0), 0.0) &&
              dm_hypot(1.5e308, 1.5e308) == inf && dm_hypot(1e308, 1e308) == 0x1.92c80954c51f5p+1023 && dm_hypot(3e300, 4e300) == 5e300 && dm_hypot(3e-310, 4e-310) == 5e-310 &&
              dm_hypot(0x1p-1074, 0) == 0x1p-1074,
          "hypot special");
}

static void test_reference(void)
{
    double maxe[F_COUNT] = {0}, bound;
    int i, n = (int)(sizeof DMATH_REF / sizeof DMATH_REF[0]), cnt[F_COUNT] = {0}, cr[F_COUNT] = {0};
    for (i = 0; i < n; i++) {
        const struct dmath_ref *t = &DMATH_REF[i];
        double res = eval(t->fn, t->x, t->y), e = ulp_err(res, t->hi, t->lo);
        bound = (t->fn == F_POW) ? 1.0 : 0.9;
        CHECK(e < bound, "%s(%a, %a) = %a, %.3f ulp from %a + %a", FN_NAME[t->fn], t->x, t->y, res, e, t->hi, t->lo);
        if (e > maxe[t->fn]) maxe[t->fn] = e;
        cnt[t->fn]++;
        cr[t->fn] += e <= 0.5;
    }
    printf("reference table (%d values), max error in ulps:\n ", n);
    for (i = 0; i < F_COUNT; i++) printf(" %s %.3f (%d/%d CR)%s", FN_NAME[i], maxe[i], cr[i], cnt[i], (i % 4 == 3) ? "\n " : "");
    printf("\n");
}

/* Faithful rounding does not imply monotonicity; check it directly along runs of consecutive doubles. */
static void test_monotonic(void)
{
    static const double sind_at[] = {1e-5, 0.5, 1.0, 14.99, 29.9999999999, 30.0, 44.9999999999, 45.0, 59.9999999999,
                                     60.0, 75.0, 89.9999999999};
    int i, j, bad = 0;
    for (i = 0; i < (int)(sizeof sind_at / sizeof sind_at[0]); i++) {
        double x = nextafter(sind_at[i], 0.0), s0, c0, t0, s1, c1, t1;
        for (j = 0; j < 20000; j++) x = nextafter(x, 0.0);
        s0 = dm_sind(x), c0 = dm_cosd(x), t0 = dm_tand(x);
        for (j = 0; j < 40000; j++) {
            x = nextafter(x, 100.0);
            s1 = dm_sind(x), c1 = dm_cosd(x), t1 = dm_tand(x);
            bad += s1 < s0 || c1 > c0 || t1 < t0;
            s0 = s1, c0 = c1, t0 = t1;
        }
    }
    CHECK(bad == 0, "sind/cosd/tand not monotonic (%d steps)", bad);
    {
        static const double at[] = {-700.0, -1.0, -1e-9, 0.0, 1e-9, 0.5, 1.0, 2.0, 100.0, 709.0};
        bad = 0;
        for (i = 0; i < (int)(sizeof at / sizeof at[0]); i++) {
            double x = at[i], e0 = dm_exp(x), l0 = dm_log(fabs(x) + 1.0), a0 = dm_atand(x), e1, l1, a1, y;
            for (j = 0; j < 20000; j++) {
                x = nextafter(x, 1000.0);
                y = fabs(x) + 1.0;
                e1 = dm_exp(x), a1 = dm_atand(x), l1 = dm_log(y);
                bad += e1 < e0 || a1 < a0 || (x > 0 && l1 < l0);
                e0 = e1, a0 = a1, l0 = l1;
            }
        }
        CHECK(bad == 0, "exp/log/atand not monotonic (%d steps)", bad);
    }
}

/* Writes a random literal in the PLOB3D syntax with value digits * 10^exp10 (decimal point and exponent
 * placed randomly, with extra leading/trailing zeros). Returns its length. */
static int make_literal(dm_rng *r, char *buf, char *dig, int nd, int exp10)
{
    int lead, trail, point, n = 0, i, e, na = 0, upper, plus;
    char all[64];
    lead = (int)(dm_rng_next(r) % 3);
    trail = (int)(dm_rng_next(r) % 3);
    for (i = 0; i < lead; i++) all[na++] = '0';
    for (i = 0; i < nd; i++) all[na++] = dig[i];
    for (i = 0; i < trail; i++) all[na++] = '0';
    /* digits all[0..na) with the point after position point (1..na; na means no fraction). */
    point = 1 + (int)(dm_rng_next(r) % (uint64_t)na);
    /* value = D * 10^(exp10) where D = digits as integer after lead stripped... we want
     * int(all) * 10^(-trail) == digits, so value = int(all) * 10^(exp10 - trail);
     * with the point after `point` digits, int(all) = A * 10^(na - point), so the written exponent is
     * e = exp10 - trail + (na - point). */
    e = exp10 - trail + (na - point);
    for (i = 0; i < na; i++) {
        if (i == point && point < na) buf[n++] = '.';
        buf[n++] = all[i];
    }
    if (e != 0 || (dm_rng_next(r) & 1)) {
        upper = (int)(dm_rng_next(r) & 1);
        plus = e >= 0 && (dm_rng_next(r) & 1);
        n += snprintf(buf + n, 16, "%s%s%d", upper ? "E" : "e", plus ? "+" : "", e);
    }
    buf[n] = '\0';
    return n;
}

static void test_parse(void)
{
    static const struct { const char *s; int rc; double v; } cases[] = {
        {"0", DM_OK, 0.0}, {"0.0", DM_OK, 0.0}, {"000", DM_OK, 0.0}, {"0e-999", DM_OK, 0.0},
        {"0.000e99999999999999999999", DM_OK, 0.0}, {"1", DM_OK, 1.0}, {"0.1", DM_OK, 0.1}, {"1.5", DM_OK, 1.5},
        {"00012.50000", DM_OK, 12.5}, {"1e22", DM_OK, 1e22}, {"1E-22", DM_OK, 1e-22}, {"1e+0", DM_OK, 1.0},
        {"10000000000000000000000", DM_OK, 1e22}, {"123456789012345", DM_OK, 123456789012345.0},
        {"0.000123456789012345", DM_OK, 0.000123456789012345}, {"123456789012345e22", DM_OK, 123456789012345e22},
        {"999999999999999e-22", DM_OK, 999999999999999e-22}, {"1e00000000000000000000000000022", DM_OK, 1e22},
        {"1234567890123456", DM_TOO_MANY_DIGITS, 0}, {"1.000000000000001", DM_TOO_MANY_DIGITS, 0},
        {"0.1234567890123456e5", DM_TOO_MANY_DIGITS, 0}, {"1e23", DM_OUT_OF_RANGE, 0}, {"1e-23", DM_OUT_OF_RANGE, 0},
        {"0.00000000000000000000001", DM_OUT_OF_RANGE, 0}, {"1e99999999999999999999999", DM_OUT_OF_RANGE, 0},
        {"", DM_SYNTAX, 0}, {".5", DM_SYNTAX, 0}, {"5.", DM_SYNTAX, 0}, {"-1", DM_SYNTAX, 0}, {"+1", DM_SYNTAX, 0},
        {"1e", DM_SYNTAX, 0}, {"1e+", DM_SYNTAX, 0}, {"1_000", DM_SYNTAX, 0}, {"1.2.3", DM_SYNTAX, 0},
        {"1 ", DM_SYNTAX, 0}, {"0x10", DM_SYNTAX, 0}, {"inf", DM_SYNTAX, 0}, {"nan", DM_SYNTAX, 0},
        {"1e5.5", DM_SYNTAX, 0}, {"1.e5", DM_SYNTAX, 0}, {"1d5", DM_SYNTAX, 0},
        {"12345678901234567890e5x", DM_SYNTAX, 0}};
    int i, mism = 0, errs = 0;
    long accepted = 0;
    dm_rng r;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        double v = -7.0;
        int rc = dm_parse_decimal(cases[i].s, strlen(cases[i].s), &v);
        CHECK(rc == cases[i].rc, "parse(\"%s\") rc %d, want %d", cases[i].s, rc, cases[i].rc);
        if (rc == DM_OK) CHECK(same(v, cases[i].v), "parse(\"%s\") = %a, want %a", cases[i].s, v, cases[i].v);
        else CHECK(v == -7.0, "parse(\"%s\") wrote *out on error", cases[i].s);
    }
    {   /* length is honoured: no terminator needed, trailing bytes ignored */
        double v = 0;
        CHECK(dm_parse_decimal("2.5xyz", 3, &v) == DM_OK && v == 2.5, "explicit length");
    }
    /* Random literals against strtod (correctly rounded on the reference platforms). */
    dm_rng_seed(&r, 3);
    for (i = 0; i < 3000000; i++) {
        char dig[20], buf[96];
        int nd = 1 + (int)(dm_rng_next(&r) % ((i & 7) ? 15 : 17)), j, exp10, rc, want, len, last = nd - 1;
        double v = 0, ref;
        for (j = 0; j < nd; j++) dig[j] = (char)('0' + dm_rng_next(&r) % 10);
        dig[0] = (char)('1' + dm_rng_next(&r) % 9);
        exp10 = (int)(dm_rng_next(&r) % 61) - 30 - nd / 2;
        len = make_literal(&r, buf, dig, nd, exp10);
        while (dig[last] == '0') last--; /* significant digits and exponent after stripping zeros */
        want = (last + 1 > 15) ? DM_TOO_MANY_DIGITS
               : (exp10 + (nd - 1 - last) > 22 || exp10 + (nd - 1 - last) < -22) ? DM_OUT_OF_RANGE : DM_OK;
        rc = dm_parse_decimal(buf, (size_t)len, &v);
        ref = strtod(buf, NULL);
        if (rc != want) errs++;
        if (rc == DM_OK) {
            accepted++;
            if (!same(v, ref)) mism++;
        }
        if (rc != want || (rc == DM_OK && !same(v, ref))) {
            CHECK(0, "parse(\"%s\"): rc %d (want %d), %a vs strtod %a", buf, rc, want, v, ref);
            break;
        }
    }
    printf("parser: %ld random literals accepted and equal to strtod, %d mismatches, %d wrong codes\n", accepted,
           mism, errs);
}

static void test_format(void)
{
    static const struct { double x; const char *s; } cases[] = {
        {0.1, "0.1"}, {1.5, "1.5"}, {-0.25, "-0.25"}, {100.0, "100"}, {1e21, "1e21"}, {1.5e-7, "1.5e-7"},
        {1e-7, "1e-7"}, {1e-6, "0.000001"}, {-0.0, "-0"}, {0.0, "0"}, {1e20, "100000000000000000000"},
        {5e-324, "5e-324"}, {1.7976931348623157e308, "1.7976931348623157e308"}, {0.30000000000000004, "0.30000000000000004"},
        {123456.789, "123456.789"}, {-1e300, "-1e300"}};
    char buf[64];
    int i;
    dm_rng r;
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        int n = dm_format(cases[i].x, buf);
        CHECK(strcmp(buf, cases[i].s) == 0 && n == (int)strlen(buf), "format(%a) = \"%s\", want \"%s\"", cases[i].x,
              buf, cases[i].s);
    }
    CHECK(dm_format(NAN, buf) == 3 && strcmp(buf, "nan") == 0, "format nan");
    CHECK(dm_format(-INFINITY, buf) == 4 && strcmp(buf, "-inf") == 0, "format -inf");
    dm_rng_seed(&r, 4);
    for (i = 0; i < 300000; i++) {
        double x = (i & 1) ? any_finite(&r) : (double)(int64_t)(dm_rng_next(&r) % 2000000) / 1000.0, v;
        int n;
        memset(buf, 'X', sizeof buf);
        n = dm_format(x, buf);
        if (!(n < 32 && buf[n] == '\0' && buf[32] == 'X' && same(strtod(buf, NULL), x))) {
            CHECK(0, "format(%a) = \"%s\" does not round-trip", x, buf);
            break;
        }
        if (dm_parse_decimal(buf, (size_t)n, &v) == DM_OK && !same(v, x)) {
            CHECK(0, "format(%a) = \"%s\" parses back to %a", x, buf, v);
            break;
        }
    }
}

static void test_rng(void)
{
    dm_rng r;
    int i;
    double lo = 1, hi = 0;
    dm_rng_seed(&r, 0);
    CHECK(dm_rng_next(&r) == 0xE220A8397B1DCDAFULL && dm_rng_next(&r) == 0x6E789E6AA1B965F4ULL &&
              dm_rng_next(&r) == 0x06C45D188009454FULL,
          "SplitMix64 reference sequence");
    dm_rng_seed(&r, 1234567);
    CHECK(dm_rng_next(&r) == 0x599ED017FB08FC85ULL, "SplitMix64 seed 1234567");
    for (i = 0; i < 1000000; i++) {
        double u = dm_rng_unit(&r);
        if (u < lo) lo = u;
        if (u > hi) hi = u;
    }
    CHECK(lo >= 0.0 && hi < 1.0 && lo < 1e-5 && hi > 1 - 1e-5, "dm_rng_unit range [%g, %g]", lo, hi);
    {
        dm_rng z = {0xFFFFFFFFFFFFFFFFULL};
        z.state -= 0x9E3779B97F4A7C15ULL; /* next state is all ones */
        CHECK(dm_rng_unit(&z) < 1.0, "dm_rng_unit < 1");
    }
}

/* ---- cross-platform hash ---------------------------------------------------------------------- */

static uint64_t fnv = 0xCBF29CE484222325ULL;
static void mix(uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++) fnv = (fnv ^ ((v >> (8 * i)) & 0xFF)) * 0x100000001B3ULL;
}

static uint64_t sweep_hash(void)
{
    dm_rng r;
    int fn, i;
    dm_rng_seed(&r, 0x504C4F42); /* "PLOB" */
    for (fn = 0; fn < F_COUNT; fn++) {
        for (i = 0; i < 200000; i++) {
            double x, y;
            gen(fn, &r, &x, &y);
            mix(bits(eval(fn, x, y)));
        }
    }
    for (i = 0; i < 100000; i++) { /* every function on arbitrary bit patterns, incl. NaN and inf */
        double x, y, s, c;
        x = from_bits(dm_rng_next(&r));
        y = from_bits(dm_rng_next(&r));
        for (fn = 0; fn < F_COUNT; fn++) mix(bits(eval(fn, x, y)));
        dm_sincosd(x, &s, &c);
        mix(bits(s));
        mix(bits(c));
        mix(bits(dm_floor(x)) ^ bits(dm_ceil(y)) ^ bits(dm_round(x)) ^ bits(dm_trunc(y)));
        mix(bits(dm_fmod(x, y)));
        mix(bits(dm_sqrt(x)) ^ bits(dm_abs(y)));
    }
    for (i = 0; i < 300000; i++) {
        char dig[20], buf[96];
        int nd = 1 + (int)(dm_rng_next(&r) % 16), j, len, rc;
        double v = 0;
        for (j = 0; j < nd; j++) dig[j] = (char)('0' + dm_rng_next(&r) % 10);
        len = make_literal(&r, buf, dig, nd, (int)(dm_rng_next(&r) % 51) - 25 - nd / 2);
        rc = dm_parse_decimal(buf, (size_t)len, &v);
        mix(((uint64_t)rc << 60) ^ bits(v));
    }
    for (i = 0; i < 1000; i++) mix(dm_rng_next(&r));
    return fnv;
}

static void dump(long n, const char *only)
{
    int fn;
    long i;
    for (fn = 0; fn < F_COUNT; fn++) {
        dm_rng r;
        if (only && strcmp(only, FN_NAME[fn]) != 0) continue;
        dm_rng_seed(&r, 1000 + (uint64_t)fn);
        for (i = 0; i < n; i++) {
            double x, y;
            gen(fn, &r, &x, &y);
            printf("%s %016llx %016llx %016llx\n", FN_NAME[fn], HX(x), HX(y), HX(eval(fn, x, y)));
        }
    }
}

int main(int argc, char **argv)
{
    int env;
    uint64_t h;
    if (argc >= 3 && strcmp(argv[1], "--dump") == 0) {
        dump(atol(argv[2]), argc >= 4 ? argv[3] : NULL);
        return 0;
    }
    env = dm_check_environment();
    CHECK(env == 0, "dm_check_environment() = %d", env);
    test_exact_ops();
    test_trig_exact();
    test_inverse_exact();
    test_exp_log_pow_hypot();
    test_reference();
    test_monotonic();
    test_parse();
    test_format();
    test_rng();
    h = sweep_hash();
    printf("dmath sweep hash: %016llx\n", (unsigned long long)h);
    printf("test_dmath: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
