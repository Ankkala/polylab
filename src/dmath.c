/* dmath.c: deterministic binary64 arithmetic for PLOB3D (see dmath.h; spec/numerics.md is normative).
 *
 * Everything below is built from IEEE 754 binary64 + - * / and sqrt, each rounded to nearest-even,
 * evaluated in exactly the order written. Parentheses are written out wherever the order matters,
 * which is nearly everywhere: (a + b) + c and a + (b + c) are different functions in floating point.
 * The only <math.h> functions used are sqrt and fabs, which are exact or correctly rounded.
 *
 * Building blocks used throughout:
 *  - Error-free transformations (TwoSum, Fast2Sum, Dekker's TwoProd). They return the rounded result
 *    of an operation and its exact rounding error, so intermediate values can be carried as unevaluated
 *    sums hi + lo ("double-doubles") of roughly 106 bits. This is how the kernels reach errors well below
 *    one ulp without fused multiply-add or wider types.
 *  - Taylor polynomials on short, exactly reduced intervals, with coefficients RN(1/n!) or RN(1/n), so
 *    every constant can be checked by anyone (scripts/dmath_gen.py regenerates them with mpmath).
 */
/* No contraction of a*b+c into fused multiply-add, before any function. GCC ignores (and warns about)
 * the standard pragma and contracts by default in its GNU dialects (-std=gnu11, the default), so it
 * gets its own per-function option; dm_check_environment() verifies the result at run time. */
#if defined(_MSC_VER) && !defined(__clang__)
#pragma fp_contract(off)
#pragma float_control(precise, on)
#elif defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("fp-contract=off") /* GCC ignores the standard pragma */
#else
#pragma STDC FP_CONTRACT OFF
#endif

#include "dmath.h"

#include <float.h>
#include <math.h>   /* sqrt, fabs only */
#include <stdio.h>  /* snprintf: dm_format only (informative) */
#include <stdlib.h> /* strtod: dm_format only (informative) */
#include <string.h> /* memcpy */

#if defined(__FAST_MATH__)
#error "dmath.c must not be compiled with -ffast-math: results would differ between platforms"
#endif
#if defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__
#error "dmath.c must not be compiled with -ffinite-math-only: NaN and infinity handling is part of the spec"
#endif
#if defined(__ASSOCIATIVE_MATH__) || defined(__RECIPROCAL_MATH__) || defined(__NO_SIGNED_ZEROS__)
#error "dmath.c must not be compiled with value-changing floating-point optimisations"
#endif
/* FLT_EVAL_METHOD 0 (each type in its own precision) and 1 (float in double; double unaffected) both
 * evaluate double expressions in binary64. 2 (x87-style long double evaluation) does not. -1 means
 * "indeterminable" (some compilers report it under certain flag combinations); it is accepted here and
 * left to the run-time excess-precision probe in dm_check_environment(). */
#if defined(FLT_EVAL_METHOD) && (FLT_EVAL_METHOD > 1 || FLT_EVAL_METHOD < -1)
#error "dmath.c needs double expressions evaluated in binary64 (FLT_EVAL_METHOD 0 or 1); use SSE2 on x86"
#endif

/* ---- Bit access ----------------------------------------------------------------------------- */

#define DMI_SIGN 0x8000000000000000ULL
#define DMI_EXP 0x7FF0000000000000ULL
#define DMI_FRAC 0x000FFFFFFFFFFFFFULL
#define DMI_ONE 0x3FF0000000000000ULL

static uint64_t dmi_bits(double x)
{
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

static double dmi_double(uint64_t u)
{
    double x;
    memcpy(&x, &u, sizeof x);
    return x;
}

/* Every NaN this module returns is this one (positive, quiet, zero payload): hardware NaNs differ
 * between x86 (negative "default NaN") and ARM (positive), and payload propagation differs too. */
static double dmi_nan(void) { return dmi_double(0x7FF8000000000000ULL); }
static double dmi_inf(void) { return dmi_double(DMI_EXP); }
static int dmi_is_nan(double x) { return (dmi_bits(x) & ~DMI_SIGN) > DMI_EXP; }
static int dmi_is_inf(double x) { return (dmi_bits(x) & ~DMI_SIGN) == DMI_EXP; }
static int dmi_is_finite(double x) { return (dmi_bits(x) & DMI_EXP) != DMI_EXP; }
static int dmi_signbit(double x) { return (int)(dmi_bits(x) >> 63); }
/* 2^k for -1022 <= k <= 1023. */
static double dmi_pow2(int k) { return dmi_double((uint64_t)(k + 1023) << 52); }

/* ---- Error-free transformations --------------------------------------------------------------- */

/* s + e == a + b exactly, s = RN(a + b) (Knuth TwoSum; no preconditions barring overflow). */
static void dmi_two_sum(double a, double b, double *s, double *e)
{
    double x = a + b;
    double bv = x - a;
    double av = x - bv;
    *s = x;
    *e = (a - av) + (b - bv);
}

/* s + e == a + b exactly, s = RN(a + b), provided a == 0 or exponent(a) >= exponent(b) (Dekker). */
static void dmi_fast_two_sum(double a, double b, double *s, double *e)
{
    double x = a + b;
    *s = x;
    *e = b - (x - a);
}

/* Veltkamp split: a == hi + lo exactly, each with at most 26 significant bits. |a| < 2^996. */
static void dmi_split(double a, double *hi, double *lo)
{
    double c = 134217729.0 * a; /* 2^27 + 1 */
    double h = c - (c - a);
    *hi = h;
    *lo = a - h;
}

/* p + e == a * b exactly, p = RN(a * b) (Dekker TwoProd), provided nothing overflows and the
 * exact error is representable (true whenever |a * b| >= 2^-969). */
static void dmi_two_prod(double a, double b, double *p, double *e)
{
    double ah, al, bh, bl;
    double x = a * b;
    dmi_split(a, &ah, &al);
    dmi_split(b, &bh, &bl);
    *p = x;
    *e = (((ah * bh) - x) + (ah * bl) + (al * bh)) + (al * bl);
}

/* ---- Generated constants (Taylor coefficients, splittings, tables) ---------------------------- */

/* BEGIN GENERATED CONSTANTS */
/* Generated by scripts/dmath_gen.py tables; do not edit by hand. */
#define DMI_PI180_HI   (0x1.1df46a2529d39p-6)   /* pi/180, high part = 0.017453292519943295 */
#define DMI_PI180_LO   (0x1.5c1d8becdd291p-62)  /* pi/180 - DMI_PI180_HI = 2.9486522708701687e-19 */
#define DMI_R180_HI    (0x1.ca5dc1a63c1f8p+5)   /* 180/pi, high part = 57.29577951308232 */
#define DMI_R180_LO    (-0x1.1e7ab456405f9p-49) /* 180/pi - DMI_R180_HI = -1.9878495670576283e-15 */
#define DMI_SQRT1_2_HI (0x1.6a09e667f3bcdp-1)   /* sqrt(2)/2, high part = 0.7071067811865476 */
#define DMI_SQRT1_2_LO (-0x1.bdd3413b26456p-55) /* sqrt(2)/2 - DMI_SQRT1_2_HI = -4.833646656726457e-17 */
#define DMI_S3         (-0x1.5555555555555p-3)  /* -1/3! = -0.16666666666666666 */
#define DMI_S5         (0x1.1111111111111p-7)   /* +1/5! = 0.008333333333333333 */
#define DMI_S7         (-0x1.a01a01a01a01ap-13) /* -1/7! = -0.0001984126984126984 */
#define DMI_S9         (0x1.71de3a556c734p-19)  /* +1/9! = 2.7557319223985893e-06 */
#define DMI_S11        (-0x1.ae64567f544e4p-26) /* -1/11! = -2.505210838544172e-08 */
#define DMI_S13        (0x1.6124613a86d09p-33)  /* +1/13! = 1.6059043836821613e-10 */
#define DMI_S15        (-0x1.ae7f3e733b81fp-41) /* -1/15! = -7.647163731819816e-13 */
#define DMI_S17        (0x1.952c77030ad4ap-49)  /* +1/17! = 2.8114572543455206e-15 */
#define DMI_S3_LO      (-0x1.5555555555555p-57) /* -1/3! - DMI_S3 = -9.25185853854297e-18 */
#define DMI_C4         (0x1.5555555555555p-5)   /* +1/4! = 0.041666666666666664 */
#define DMI_C6         (-0x1.6c16c16c16c17p-10) /* -1/6! = -0.001388888888888889 */
#define DMI_C8         (0x1.a01a01a01a01ap-16)  /* +1/8! = 2.48015873015873e-05 */
#define DMI_C10        (-0x1.27e4fb7789f5cp-22) /* -1/10! = -2.755731922398589e-07 */
#define DMI_C12        (0x1.1eed8eff8d898p-29)  /* +1/12! = 2.08767569878681e-09 */
#define DMI_C14        (-0x1.93974a8c07c9dp-37) /* -1/14! = -1.1470745597729725e-11 */
#define DMI_C16        (0x1.ae7f3e733b81fp-45)  /* +1/16! = 4.779477332387385e-14 */
#define DMI_A3         (-0x1.5555555555555p-2)  /* -1/3 = -0.3333333333333333 */
#define DMI_A5         (0x1.999999999999ap-3)   /* +1/5 = 0.2 */
#define DMI_A7         (-0x1.2492492492492p-3)  /* -1/7 = -0.14285714285714285 */
#define DMI_A9         (0x1.c71c71c71c71cp-4)   /* +1/9 = 0.1111111111111111 */
#define DMI_A11        (-0x1.745d1745d1746p-4)  /* -1/11 = -0.09090909090909091 */
#define DMI_A13        (0x1.3b13b13b13b14p-4)   /* +1/13 = 0.07692307692307693 */
#define DMI_Q3         (0x1.5555555555555p-1)   /* 2/3 = 0.6666666666666666 */
#define DMI_Q5         (0x1.999999999999ap-2)   /* 2/5 = 0.4 */
#define DMI_Q7         (0x1.2492492492492p-2)   /* 2/7 = 0.2857142857142857 */
#define DMI_Q9         (0x1.c71c71c71c71cp-3)   /* 2/9 = 0.2222222222222222 */
#define DMI_Q11        (0x1.745d1745d1746p-3)   /* 2/11 = 0.18181818181818182 */
#define DMI_P3         (0x1.5555555555555p-3)   /* 1/3! = 0.16666666666666666 */
#define DMI_P4         (0x1.5555555555555p-5)   /* 1/4! = 0.041666666666666664 */
#define DMI_P5         (0x1.1111111111111p-7)   /* 1/5! = 0.008333333333333333 */
#define DMI_P6         (0x1.6c16c16c16c17p-10)  /* 1/6! = 0.001388888888888889 */
#define DMI_P7         (0x1.a01a01a01a01ap-13)  /* 1/7! = 0.0001984126984126984 */
#define DMI_LN2_HI     (0x1.62e42fefa0000p-1)   /* ln 2 rounded to 37 significant bits = 0.6931471805582987 */
#define DMI_LN2_LO     (0x1.cf79abc9e3b3ap-40)  /* ln 2 - DMI_LN2_HI = 1.6465949582897082e-12 */
#define DMI_INV_L      (0x1.71547652b82fep+5)   /* 32/ln 2 = 46.16624130844683 */
/* atan(i/16) in degrees, i = 0..16, as double-doubles {hi, lo}. */
static const double DMI_ATAN[17][2] = {
    {0x0p+0, 0x0p+0},
    {0x1.c9c55326164cfp+1, -0x1.88708ff33aabap-55},
    {0x1.c80044927fe83p+2, -0x1.2a9346eb4b87bp-53},
    {0x1.53d4374d3c2a3p+3, 0x1.c5b7fa992d71fp-52},
    {0x1.c128e80fae02ep+3, -0x1.0fc10e257c651p-53},
    {0x1.15aa15bcab87ep+4, 0x1.2f23fe5f78d35p-52},
    {0x1.48e58fac13547p+4, 0x1.bdef92fae944fp-51},
    {0x1.7a11ee6220071p+4, -0x1.63c539bb8dcc2p-55},
    {0x1.a90a731a61dc4p+4, -0x1.80b27b26e182bp-51},
    {0x1.d5b95bc765110p+4, 0x1.6f006acd20fc1p-52},
    {0x1.000b0659f5545p+5, 0x1.0e62435c62f2fp-49},
    {0x1.141174800a666p+5, 0x1.e004defca5108p-50},
    {0x1.26f58ce59e23cp+5, 0x1.80b27b26e182bp-50},
    {0x1.38c03916765b8p+5, 0x1.50a2d34ee7050p-49},
    {0x1.497cc65551cf8p+5, -0x1.2dd089737cc28p-49},
    {0x1.5938181bde651p+5, 0x1.ea28ab192aaf3p-51},
    {0x1.6800000000000p+5, 0x0p+0}
};
/* ln(j/16), j = 11..22 (index j - 11), as double-doubles {hi, lo}. */
static const double DMI_LOGC[12][2] = {
    {-0x1.7fafa3bd8151cp-2, 0x1.219024acd3b77p-58},
    {-0x1.269621134db92p-2, -0x1.e0efadd9db02bp-56},
    {-0x1.a93ed3c8ad9e3p-3, -0x1.bcafa9de97203p-57},
    {-0x1.1178e8227e47cp-3, 0x1.0e63a5f01c691p-58},
    {-0x1.08598b59e3a07p-4, 0x1.dd7009902bf32p-58},
    {0x0p+0, 0x0p+0},
    {0x1.f0a30c01162a6p-5, 0x1.85f325c5bbacdp-59},
    {0x1.e27076e2af2e6p-4, -0x1.61578001e0162p-60},
    {0x1.5ff3070a793d4p-3, -0x1.bc60efafc6f6ep-58},
    {0x1.c8ff7c79a9a22p-3, -0x1.4f689f8434012p-57},
    {0x1.1675cababa60ep-2, 0x1.ce63eab883717p-61},
    {0x1.4618bc21c5ec2p-2, 0x1.f42decdeccf1dp-56}
};
/* 2^(j/32), j = 0..31, as double-doubles {hi, lo}. */
static const double DMI_EXP2[32][2] = {
    {0x1.0000000000000p+0, 0x0p+0},
    {0x1.059b0d3158574p+0, 0x1.d73e2a475b465p-55},
    {0x1.0b5586cf9890fp+0, 0x1.8a62e4adc610bp-54},
    {0x1.11301d0125b51p+0, -0x1.6c51039449b3ap-54},
    {0x1.172b83c7d517bp+0, -0x1.19041b9d78a76p-55},
    {0x1.1d4873168b9aap+0, 0x1.e016e00a2643cp-54},
    {0x1.2387a6e756238p+0, 0x1.9b07eb6c70573p-54},
    {0x1.29e9df51fdee1p+0, 0x1.612e8afad1255p-55},
    {0x1.306fe0a31b715p+0, 0x1.6f46ad23182e4p-55},
    {0x1.371a7373aa9cbp+0, -0x1.63aeabf42eae2p-54},
    {0x1.3dea64c123422p+0, 0x1.ada0911f09ebcp-55},
    {0x1.44e086061892dp+0, 0x1.89b7a04ef80d0p-59},
    {0x1.4bfdad5362a27p+0, 0x1.d4397afec42e2p-56},
    {0x1.5342b569d4f82p+0, -0x1.07abe1db13cadp-55},
    {0x1.5ab07dd485429p+0, 0x1.6324c054647adp-54},
    {0x1.6247eb03a5585p+0, -0x1.383c17e40b497p-54},
    {0x1.6a09e667f3bcdp+0, -0x1.bdd3413b26456p-54},
    {0x1.71f75e8ec5f74p+0, -0x1.16e4786887a99p-55},
    {0x1.7a11473eb0187p+0, -0x1.41577ee04992fp-55},
    {0x1.82589994cce13p+0, -0x1.d4c1dd41532d8p-54},
    {0x1.8ace5422aa0dbp+0, 0x1.6e9f156864b27p-54},
    {0x1.93737b0cdc5e5p+0, -0x1.75fc781b57ebcp-57},
    {0x1.9c49182a3f090p+0, 0x1.c7c46b071f2bep-56},
    {0x1.a5503b23e255dp+0, -0x1.d2f6edb8d41e1p-54},
    {0x1.ae89f995ad3adp+0, 0x1.7a1cd345dcc81p-54},
    {0x1.b7f76f2fb5e47p+0, -0x1.5584f7e54ac3bp-56},
    {0x1.c199bdd85529cp+0, 0x1.11065895048ddp-55},
    {0x1.cb720dcef9069p+0, 0x1.503cbd1e949dbp-56},
    {0x1.d5818dcfba487p+0, 0x1.2ed02d75b3707p-55},
    {0x1.dfc97337b9b5fp+0, -0x1.1a5cd4f184b5cp-54},
    {0x1.ea4afa2a490dap+0, -0x1.e9c23179c2893p-54},
    {0x1.f50765b6e4540p+0, 0x1.9d3e12dd8a18bp-54}
};
/* 10^0 .. 10^22, all exact in binary64. */
static const double DMI_POW10[23] = {
    1e0, 1e1, 1e2, 1e3, 1e4, 1e5,
    1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
    1e12, 1e13, 1e14, 1e15, 1e16, 1e17,
    1e18, 1e19, 1e20, 1e21, 1e22
};
/* END GENERATED CONSTANTS */

/* ---- Exact operations ------------------------------------------------------------------------- */

double dm_sqrt(double x)
{
    if (dmi_is_nan(x) || x < 0.0) return dmi_nan(); /* sqrt(-0) is -0 */
    return sqrt(x);
}

double dm_abs(double x) { return dmi_is_nan(x) ? dmi_nan() : fabs(x); }

/* Clears the fraction bits below the binary point. */
double dm_trunc(double x)
{
    uint64_t u = dmi_bits(x);
    int e = (int)((u >> 52) & 0x7FF) - 1023;
    if (e >= 52) return dmi_is_nan(x) ? dmi_nan() : x; /* integral, or inf */
    if (e < 0) return dmi_double(u & DMI_SIGN);        /* |x| < 1: signed zero */
    return dmi_double(u & ~(DMI_FRAC >> e));
}

/* t - 1 and t + 1 are exact: t is an integer of magnitude below 2^52 whenever they run. */
double dm_floor(double x)
{
    double t = dm_trunc(x);
    return (x < t) ? t - 1.0 : t;
}

double dm_ceil(double x)
{
    double t = dm_trunc(x);
    return (x > t) ? t + 1.0 : t;
}

/* Half away from zero. x - t is exact (it is just the low bits of x). */
double dm_round(double x)
{
    double t = dm_trunc(x);
    double d = x - t;
    if (d >= 0.5) return t + 1.0;
    if (d <= -0.5) return t - 1.0;
    return t;
}

/* Exact remainder x - n*y with n = trunc(x/y), by binary long division on the integer significands. */
double dm_fmod(double x, double y)
{
    uint64_t ux = dmi_bits(x), uy = dmi_bits(y);
    uint64_t sx = ux & DMI_SIGN, ax = ux & ~DMI_SIGN, ay = uy & ~DMI_SIGN;
    uint64_t mx, my;
    int ex, ey;
    if (ay == 0 || ax >= DMI_EXP || ay > DMI_EXP) return dmi_nan(); /* y = 0, x inf/NaN, y NaN */
    if (ax < ay) return x;                                          /* |x| < |y|, incl. y = inf */
    if (ax == ay) return dmi_double(sx);                            /* signed zero */
    ex = (int)(ax >> 52);
    ey = (int)(ay >> 52);
    /* Significands as integers in [2^52, 2^53): value = m * 2^(e - 1075). */
    if (ex == 0) {
        mx = ax, ex = 1;
        while (mx < (1ULL << 52)) mx <<= 1, ex--;
    } else {
        mx = (ax & DMI_FRAC) | (1ULL << 52);
    }
    if (ey == 0) {
        my = ay, ey = 1;
        while (my < (1ULL << 52)) my <<= 1, ey--;
    } else {
        my = (ay & DMI_FRAC) | (1ULL << 52);
    }
    for (; ex > ey; ex--) {
        if (mx >= my) mx -= my;
        mx <<= 1;
    }
    if (mx >= my) mx -= my;
    if (mx == 0) return dmi_double(sx);
    while (mx < (1ULL << 52)) mx <<= 1, ex--;
    if (ex > 0) return dmi_double(sx | ((uint64_t)ex << 52) | (mx & DMI_FRAC));
    return dmi_double(sx | (mx >> (1 - ex))); /* subnormal; the shifted-out bits are zero */
}

/* In the form the SSE min and max instructions have (the second operand when the two are equal),
 * that operand a: a compiler that makes `a <= b ? a : b` one of them may take it for min(a, b) and
 * return b for -0.0 and 0.0 (MSVC 19.52 does, under /fp:precise). */
double dm_min(double a, double b) { return (b < a) ? b : a; }
double dm_max(double a, double b) { return (b > a) ? b : a; }

/* ---- Trigonometry in degrees ------------------------------------------------------------------ */

/* x = u * pi/180 as a double-double xh + xl (relative error below 2^-104). */
static void dmi_rad(double u, double *xh, double *xl)
{
    double e;
    dmi_two_prod(u, DMI_PI180_HI, xh, &e);
    *xl = e + (u * DMI_PI180_LO);
}

/* sin(u degrees) as a double-double, 0 <= u <= 45. Taylor series to x^17: the omitted terms are
 * below 2^-62 relative on [0, pi/4]. x and the cubic term -x^3/6 (up to 11% of the result) are carried
 * as double-doubles; the rest (x^5/120 - ..., at most 0.4%) is evaluated in double by Horner's rule.
 * (The cubic term in plain double would cost about 0.3 ulp, which tand, a quotient, would feel.) */
static void dmi_sin_kernel(double u, double *hi, double *lo)
{
    double xh, xl, zh, zl, ch, cl, th, tl, q, sh, se, l;
    if (u == 30.0) {
        *hi = 0.5, *lo = 0.0;
        return;
    }
    if (u == 45.0) {
        *hi = DMI_SQRT1_2_HI, *lo = DMI_SQRT1_2_LO;
        return;
    }
    if (u < 0x1p-900) { /* sin x = x far below an ulp; scale so TwoProd stays exact (u = 0 gives +0) */
        double v = u * 0x1p600, e;
        dmi_two_prod(v, DMI_PI180_HI, &xh, &e);
        *hi = (xh + (e + (v * DMI_PI180_LO))) * 0x1p-600;
        *lo = 0.0;
        return;
    }
    dmi_rad(u, &xh, &xl);
    dmi_two_prod(xh, xh, &zh, &zl); /* xh^2 = zh + zl */
    dmi_two_prod(zh, xh, &ch, &cl);
    cl = cl + (zl * xh); /* xh^3 = ch + cl */
    dmi_two_prod(ch, DMI_S3, &th, &tl);
    tl = tl + ((ch * DMI_S3_LO) + (cl * DMI_S3)); /* -xh^3/6 = th + tl */
    q = (ch * zh) * (DMI_S5 + zh * (DMI_S7 + zh * (DMI_S9 + zh * (DMI_S11 + zh * (DMI_S13 + zh * (DMI_S15 + zh * DMI_S17))))));
    dmi_fast_two_sum(xh, th, &sh, &se);                  /* |th| < |xh| */
    l = se + ((xl - ((0.5 * zh) * xl)) + (tl + q));      /* + xl cos(xh), to second order */
    dmi_fast_two_sum(sh, l, hi, lo);
}

/* cos(u degrees) as a double-double, 0 <= u <= 45. 1 - x^2/2 is formed exactly from the
 * double-double square; the rest (x^4/24 - ..., at most 1.6% of the result) by Horner's rule. */
static void dmi_cos_kernel(double u, double *hi, double *lo)
{
    double xh, xl, zh, zl, hz, w, e, r, s;
    if (u == 45.0) {
        *hi = DMI_SQRT1_2_HI, *lo = DMI_SQRT1_2_LO;
        return;
    }
    if (u < 0x1p-900) { /* x^2/2 is far below an ulp of 1 (u = 0 included) */
        *hi = 1.0, *lo = 0.0;
        return;
    }
    dmi_rad(u, &xh, &xl);
    dmi_two_prod(xh, xh, &zh, &zl);
    zl = zl + ((2.0 * xh) * xl); /* x^2 = zh + zl */
    hz = 0.5 * zh;
    dmi_fast_two_sum(1.0, -hz, &w, &e); /* 1 - x^2/2 = w + e - zl/2 */
    r = (zh * zh) * (DMI_C4 + zh * (DMI_C6 + zh * (DMI_C8 + zh * (DMI_C10 + zh * (DMI_C12 + zh * (DMI_C14 + zh * DMI_C16))))));
    s = e + (r - (0.5 * zl));
    dmi_fast_two_sum(w, s, hi, lo);
}

/* Reduces a = |deg| (finite) exactly: a = 360k + 90q + v with v in [0, 90), q in 0..3, then returns
 * u = v (swap = 0) or u = 90 - v (swap = 1) so that u is in [0, 45]. Every subtraction is exact
 * (Sterbenz: the operands are within a factor of two). */
static double dmi_reduce90(double a, int *q, int *swap)
{
    double r = dm_fmod(a, 360.0);
    int qq = 0;
    if (r >= 180.0) r = r - 180.0, qq = 2;
    if (r >= 90.0) r = r - 90.0, qq += 1;
    *q = qq;
    *swap = r > 45.0;
    return *swap ? 90.0 - r : r;
}

/* Shared by dm_sind, dm_cosd and dm_sincosd so all three give the same bits. */
static void dmi_sincosd(double deg, int want_sin, int want_cos, double *s, double *c)
{
    int q, swap, sel;
    double u, sh = 0.0, sl, ch = 0.0, cl, vs, vc;
    if (!dmi_is_finite(deg)) {
        *s = *c = dmi_nan();
        return;
    }
    u = dmi_reduce90(fabs(deg), &q, &swap);
    /* sin(90q + v) is sin v, cos v, -sin v, -cos v for q = 0..3; cos(90q + v) is cos v, -sin v, -cos v,
     * sin v. With v = 90 - u when swap, sin v = cos u and cos v = sin u. */
    sel = (q & 1) ^ swap;
    if (want_sin || want_cos) {
        if ((want_sin && !sel) || (want_cos && sel)) dmi_sin_kernel(u, &sh, &sl);
        if ((want_sin && sel) || (want_cos && !sel)) dmi_cos_kernel(u, &ch, &cl);
    }
    vs = sel ? ch : sh;
    vc = sel ? sh : ch;
    /* Negation as 0 - v: a zero result stays +0, so sind(180) = +0 and cosd(90) = cosd(270) = +0. */
    if (q >= 2) vs = 0.0 - vs;
    if (q == 1 || q == 2) vc = 0.0 - vc;
    *s = dmi_signbit(deg) ? -vs : vs; /* sin is odd: sind(-x) = -sind(x), including sind(-0) = -0 */
    *c = vc;                          /* cos is even */
}

double dm_sind(double deg)
{
    double s, c;
    dmi_sincosd(deg, 1, 0, &s, &c);
    return s;
}

double dm_cosd(double deg)
{
    double s, c;
    dmi_sincosd(deg, 0, 1, &s, &c);
    return c;
}

void dm_sincosd(double deg, double *s, double *c) { dmi_sincosd(deg, 1, 1, s, c); }

/* RN((ah + al) / (bh + bl)): the quotient's exact remainder (via TwoProd) corrects the first guess. */
static double dmi_dd_div(double ah, double al, double bh, double bl)
{
    double q = ah / bh, p, e;
    dmi_two_prod(q, bh, &p, &e);
    return q + (((((ah - p) - e) + al) - (q * bl)) / bh);
}

double dm_tand(double deg)
{
    double r, u, sh, sl, ch, cl, t;
    int neg = 0;
    if (!dmi_is_finite(deg)) return dmi_nan();
    r = dm_fmod(fabs(deg), 180.0); /* tan has period 180 */
    if (r == 90.0) return dmi_nan();
    if (r > 90.0) r = 180.0 - r, neg = 1; /* tan(180 - v) = -tan v; exact */
    u = (r > 45.0) ? 90.0 - r : r;        /* tan(90 - u) = cos u / sin u */
    dmi_sin_kernel(u, &sh, &sl);
    dmi_cos_kernel(u, &ch, &cl);
    t = (r > 45.0) ? dmi_dd_div(ch, cl, sh, sl) : dmi_dd_div(sh, sl, ch, cl);
    if (neg) t = -t; /* t > 0 here */
    return dmi_signbit(deg) ? -t : t;
}

/* atan(t) in degrees as a double-double, for t = th + tl with 0 <= th <= 1 (or barely above).
 * With c = i/16 the nearest sixteenth, atan t = atan c + atan r, r = (t - c)/(1 + t c), |r| <= 1/32;
 * atan c comes from a table and atan r from its Taylor series to r^13 (omitted terms < 2^-70 relative). */
static void dmi_atand_kernel(double th, double tl, double *hi, double *lo)
{
    int i;
    double rh, rl, z, p, tail, mh, ml, sh, se, l;
    if (th < 0x1p-900) { /* atan t = t far below an ulp; scale so TwoProd stays exact */
        double v = th * 0x1p600, e;
        dmi_two_prod(v, DMI_R180_HI, &mh, &e);
        *hi = (mh + (e + ((v * DMI_R180_LO) + ((tl * 0x1p600) * DMI_R180_HI)))) * 0x1p-600;
        *lo = 0.0;
        return;
    }
    i = (int)((th * 16.0) + 0.5);
    if (i == 0) {
        rh = th, rl = tl;
    } else {
        double c = (double)i * 0.0625;
        double nh = th - c; /* exact (Sterbenz) */
        double ph, pl, dh, de, dl, qp, qe;
        dmi_two_prod(th, c, &ph, &pl);
        pl = pl + (tl * c);
        dmi_fast_two_sum(1.0, ph, &dh, &de); /* 1 + t c = dh + dl */
        dl = de + pl;
        rh = nh / dh;
        dmi_two_prod(rh, dh, &qp, &qe);
        rl = ((((nh - qp) - qe) + tl) - (rh * dl)) / dh;
    }
    z = rh * rh;
    p = DMI_A3 + z * (DMI_A5 + z * (DMI_A7 + z * (DMI_A9 + z * (DMI_A11 + z * DMI_A13))));
    tail = (rh * z) * p; /* atan(rh) - rh */
    /* atan r = rh + rl (1 - r^2) + tail, times 180/pi, plus the table entry. */
    dmi_two_prod(rh, DMI_R180_HI, &mh, &ml);
    ml = ml + ((rh * DMI_R180_LO) + (((rl - (rl * z)) + tail) * DMI_R180_HI));
    dmi_two_sum(DMI_ATAN[i][0], mh, &sh, &se);
    l = se + (DMI_ATAN[i][1] + ml);
    dmi_fast_two_sum(sh, l, hi, lo);
}

/* The angle of the point (x, y) in degrees for x, y >= 0 given as double-doubles (the larger of the
 * two in [2^-600, 2^600]; the smaller may be anything down to 0, the kernel's tiny path covers a
 * ratio below 2^-900), rounded to double; with mirror, 180 minus that angle.
 * The smaller-over-larger ratio keeps the kernel argument in [0, 1]; then
 *   angle = K (y <= x) or 90 - K (y > x),  180 - angle = 180 - K or 90 + K,
 * evaluated as one double-double sum off +- K and a single final rounding. */
static double dmi_angle(double yh, double yl, double xh, double xl, int mirror)
{
    double th, tl, kh, kl, off, s, e;
    int swap = yh > xh;
    double nh = swap ? xh : yh, nl = swap ? xl : yl, dh = swap ? yh : xh, dl = swap ? yl : xl;
    double p, pe;
    th = nh / dh;
    dmi_two_prod(th, dh, &p, &pe);
    tl = ((((nh - p) - pe) + nl) - (th * dl)) / dh;
    dmi_atand_kernel(th, tl, &kh, &kl);
    off = swap ? 90.0 : (mirror ? 180.0 : 0.0);
    if (swap != mirror) kh = -kh, kl = -kl;
    dmi_two_sum(off, kh, &s, &e);
    return s + (e + kl);
}

/* Finite x > 0 as m * 2^e with m in [1, 2) (exact). */
static double dmi_frexp(double x, int *e)
{
    uint64_t u = dmi_bits(x);
    int k = 0;
    if (u < (1ULL << 52)) u = dmi_bits(x * 0x1p54), k = -54;
    *e = k + (int)(u >> 52) - 1023;
    return dmi_double((u & DMI_FRAC) | DMI_ONE);
}

double dm_atan2d(double y, double x)
{
    double ax = fabs(x), ay = fabs(y), a, mx, my;
    int ex, ey;
    if (dmi_is_nan(x) || dmi_is_nan(y)) return dmi_nan();
    if (y == 0.0) return (x < 0.0) ? 180.0 : y; /* +-0 for x >= 0 (incl. x = +-0), 180 for x < 0 */
    if (x == 0.0) return (y > 0.0) ? 90.0 : -90.0;
    if (dmi_is_inf(ax) || dmi_is_inf(ay)) {
        if (dmi_is_inf(ay)) a = dmi_is_inf(ax) ? ((x > 0.0) ? 45.0 : 135.0) : 90.0;
        else a = (x > 0.0) ? 0.0 : 180.0;
    } else {
        /* Only the ratio matters: write |x| = mx 2^ex, |y| = my 2^ey and scale (exactly) so that the
         * larger exponent is 0. When the exponents differ by more than 600 the smaller-over-larger
         * ratio K (in degrees) is below 2^-590, far under half an ulp of 90 or 180. */
        mx = dmi_frexp(ax, &ex);
        my = dmi_frexp(ay, &ey);
        if (ey - ex > 600) a = 90.0;               /* 90 -+ K */
        else if (ex - ey > 600 && x < 0.0) a = 180.0; /* 180 - K */
        else if (ex - ey > 600) {                  /* K itself: RN((my/mx) 2^(ey-ex) 180/pi) */
            double qh = my / mx, p, pe, ql, ph, pl;
            dmi_two_prod(qh, mx, &p, &pe);
            ql = ((my - p) - pe) / mx;
            dmi_two_prod(qh, DMI_R180_HI, &ph, &pl);
            pl = pl + ((qh * DMI_R180_LO) + (ql * DMI_R180_HI));
            a = (ey - ex < -1200) ? 0.0 : ((ph + pl) * 0x1p-600) * dmi_pow2(ey - ex + 600);
        } else if (ey >= ex) {
            a = dmi_angle(my, 0.0, mx * dmi_pow2(ex - ey), 0.0, x < 0.0);
        } else {
            a = dmi_angle(my * dmi_pow2(ey - ex), 0.0, mx, 0.0, x < 0.0);
        }
    }
    if (y > 0.0) return a;
    return (a == 180.0) ? 180.0 : -a; /* the range is (-180, 180]: -180 becomes 180 */
}

double dm_atand(double x) { return dm_atan2d(x, 1.0); }

/* sqrt(1 - a^2) as a double-double for 0 <= a < 1. 1 - a^2 is formed exactly as a double-double:
 * from a^2 by TwoProd when a < 1/2, else as (1 - a)(1 + a) where 1 - a is exact. */
static void dmi_sqrt1m2(double a, double *sh, double *sl)
{
    double wh, wl, s, p, pe;
    if (a < 0.5) {
        double ph, pl, e;
        dmi_two_prod(a, a, &ph, &pl);
        dmi_fast_two_sum(1.0, -ph, &wh, &e);
        wl = e - pl;
    } else {
        double d = 1.0 - a, bh, bl, pl;
        dmi_fast_two_sum(1.0, a, &bh, &bl);
        dmi_two_prod(d, bh, &wh, &pl);
        wl = pl + (d * bl);
    }
    s = sqrt(wh);
    dmi_two_prod(s, s, &p, &pe);
    *sh = s;
    *sl = (((wh - p) - pe) + wl) / (2.0 * s); /* one Newton step on the double-double */
}

double dm_asind(double x)
{
    double a = fabs(x), ch, cl, r;
    if (dmi_is_nan(x) || a > 1.0) return dmi_nan();
    if (a == 0.0) return x;
    if (a == 1.0) r = 90.0;
    else {
        dmi_sqrt1m2(a, &ch, &cl);
        r = dmi_angle(a, 0.0, ch, cl, 0); /* asin a = atan2(a, sqrt(1 - a^2)) */
    }
    return (x < 0.0) ? -r : r;
}

double dm_acosd(double x)
{
    double a = fabs(x), sh, sl;
    if (dmi_is_nan(x) || a > 1.0) return dmi_nan();
    if (a == 0.0) return 90.0;
    if (a == 1.0) return (x > 0.0) ? 0.0 : 180.0;
    dmi_sqrt1m2(a, &sh, &sl);
    return dmi_angle(sh, sl, a, 0.0, x < 0.0); /* acos a = atan2(sqrt(1 - a^2), a); acos(-a) = 180 - acos a */
}

/* ---- Exponential and logarithm ---------------------------------------------------------------- */

/* RN(exp(h + l)) for |l| <= ulp(h). exp(x) = 2^k * 2^(j/32) * exp(r), with n = 32k + j the integer
 * nearest x * 32/ln2 and r = x - n ln2/32, |r| <= 0.0109 (to 1e-12); exp(r) - 1 - r from its Taylor
 * series to r^7 (omitted terms < 2^-67 relative), 2^(j/32) from a double-double table. */
static double dmi_exp_dd(double h, double l)
{
    double t, n, a, b, rh, rl, q, p, th, lo, m;
    int ni, j, k;
    if (dmi_is_nan(h)) return dmi_nan();
    if (h > 710.0) return dmi_inf();
    if (h < -746.0) return 0.0;
    t = h * DMI_INV_L;
    n = (t + 0x1.8p52) - 0x1.8p52; /* nearest integer, ties to even (|t| < 2^51) */
    ni = (int)n;
    a = h - (n * (DMI_LN2_HI * 0.03125)); /* n * LN2_HI/32 is exact: |n| < 2^16, LN2_HI has 37 bits */
    b = l - (n * (DMI_LN2_LO * 0.03125));
    dmi_two_sum(a, b, &rh, &rl);
    q = (rh * rh) * (0.5 + rh * (DMI_P3 + rh * (DMI_P4 + rh * (DMI_P5 + rh * (DMI_P6 + rh * DMI_P7)))));
    p = rh + (rl + q); /* exp(r) - 1 */
    j = ni % 32;
    if (j < 0) j += 32;
    k = (ni - j) / 32;
    th = DMI_EXP2[j][0];
    lo = DMI_EXP2[j][1] + (th * p); /* 2^(j/32) exp(r) = th + lo */
    if (k > -1022) {                /* normal result (or overflow): one rounding, then exact scaling */
        m = th + lo;
        if (k > 1023) return (m * 0x1p1023) * 2.0;
        return m * dmi_pow2(k);
    }
    /* Possibly subnormal: v = 2^(k+1022) (th + lo) is the result in units of 2^-1022. Below 1 its
     * ulp there is 2^-52, so round once by adding 1 (whose ulp is 2^-52) instead of rounding twice. */
    {
        double s = dmi_pow2(k + 1022), vh = th * s, vl = lo * s, w, e;
        m = vh + vl;
        if (m >= 1.0) return m * 0x1p-1022;
        dmi_two_sum(1.0, vh, &w, &e);
        w = w + (e + vl);
        return (w - 1.0) * 0x1p-1022;
    }
}

/* log(x) as a double-double for finite x > 0. x = 2^k m with m in [0.703125, 1.40625); c = j/16 is
 * the nearest sixteenth to m and log m = log c + 2 atanh(s), s = (m - c)/(m + c), |s| < 0.0233;
 * log c from a double-double table, 2 atanh(s) = 2s + s^3 (2/3 + 2s^2/5 + ...) to s^11 (omitted
 * terms < 2^-69 relative). */
static void dmi_log_dd(double x, double *hi, double *lo)
{
    uint64_t u = dmi_bits(x);
    int k = 0, j;
    double m, c, num, dh, dl, sh, sl, p, pe, z, tail, kd, a, ae, b, be, l;
    if (u < (1ULL << 52)) { /* subnormal: scale into the normal range (exact) */
        u = dmi_bits(x * 0x1p54);
        k = -54;
    }
    k += (int)(u >> 52) - 1023;
    m = dmi_double((u & DMI_FRAC) | DMI_ONE); /* [1, 2) */
    if (m >= 1.40625) m = m * 0.5, k += 1;
    j = (int)((m * 16.0) + 0.5); /* 11..22 */
    c = (double)j * 0.0625;
    num = m - c; /* exact (Sterbenz) */
    dmi_two_sum(m, c, &dh, &dl);
    sh = num / dh;
    dmi_two_prod(sh, dh, &p, &pe);
    sl = (((num - p) - pe) - (sh * dl)) / dh;
    z = sh * sh;
    tail = ((sh * z) * (DMI_Q3 + z * (DMI_Q5 + z * (DMI_Q7 + z * (DMI_Q9 + z * DMI_Q11))))) + ((2.0 * z) * sl);
    /* log x = k ln2 + log c + 2s + tail; the large parts are summed error-free. */
    kd = (double)k;
    dmi_two_sum(kd * DMI_LN2_HI, DMI_LOGC[j - 11][0], &a, &ae);
    dmi_two_sum(a, 2.0 * sh, &b, &be);
    l = ((ae + be) + ((kd * DMI_LN2_LO) + DMI_LOGC[j - 11][1])) + ((2.0 * sl) + tail);
    dmi_fast_two_sum(b, l, hi, lo);
}

double dm_exp(double x)
{
    if (dmi_is_inf(x)) return (x > 0.0) ? x : 0.0;
    return dmi_exp_dd(x, 0.0);
}

double dm_log(double x)
{
    double h, l;
    if (dmi_is_nan(x) || x < 0.0) return dmi_nan();
    if (x == 0.0) return -dmi_inf();
    if (dmi_is_inf(x)) return x;
    dmi_log_dd(x, &h, &l);
    return h;
}

/* Special cases first (C99 Annex F values, see the spec), then |x|^y = exp(y log|x|) with
 * y log|x| carried as a double-double, so the result is within about half an ulp. */
double dm_pow(double x, double y)
{
    double ax = fabs(x), lh, ll, ph, pl, r;
    int yint, yodd, neg;
    if (y == 0.0) return 1.0;
    if (x == 1.0) return 1.0;
    if (dmi_is_nan(x) || dmi_is_nan(y)) return dmi_nan();
    yint = dmi_is_finite(y) && dm_trunc(y) == y;
    yodd = yint && fabs(y) < 0x1p53 && dm_trunc(y * 0.5) != y * 0.5;
    if (dmi_is_inf(y)) {
        if (ax == 1.0) return 1.0;
        return ((ax > 1.0) == (y > 0.0)) ? dmi_inf() : 0.0;
    }
    if (x == 0.0) {
        if (y > 0.0) return yodd ? x : 0.0;
        return (yodd && dmi_signbit(x)) ? -dmi_inf() : dmi_inf();
    }
    if (dmi_is_inf(x)) {
        if (x > 0.0) return (y > 0.0) ? x : 0.0;
        if (y > 0.0) return yodd ? x : dmi_inf();
        return yodd ? -0.0 : 0.0;
    }
    if (x < 0.0 && !yint) return dmi_nan();
    neg = x < 0.0 && yodd;
    if (ax == 1.0) r = 1.0;                  /* x = -1 */
    else if (y == 1.0) r = ax;               /* the cases below are correctly rounded directly */
    else if (y == 2.0) r = ax * ax;
    else if (y == -1.0) r = 1.0 / ax;
    else if (y == 0.5) r = sqrt(ax);
    else if (fabs(y) >= 0x1p64) r = ((ax > 1.0) == (y > 0.0)) ? dmi_inf() : 0.0; /* |y log x| > 2^11 */
    else {
        dmi_log_dd(ax, &lh, &ll);
        dmi_two_prod(y, lh, &ph, &pl);
        pl = pl + (y * ll);
        if (ph > 710.0) r = dmi_inf();
        else if (ph < -746.0) r = 0.0;
        else {
            double h, l;
            dmi_fast_two_sum(ph, pl, &h, &l);
            r = dmi_exp_dd(h, l);
        }
    }
    return neg ? -r : r;
}

/* sqrt(x^2 + y^2): the sum of squares is formed exactly as a double-double (after exact power-of-two
 * scaling into [2^-450, 2^450]), then the square root gets one correction step, so the result is
 * within about half an ulp (a subnormal result may be rounded twice). */
double dm_hypot(double x, double y)
{
    double ax = fabs(x), ay = fabs(y), a, b, sc = 1.0, ah, al, bh, bl, sh, se, sl, r, p, pe;
    if (dmi_is_inf(ax) || dmi_is_inf(ay)) return dmi_inf();
    if (dmi_is_nan(ax) || dmi_is_nan(ay)) return dmi_nan();
    a = (ax >= ay) ? ax : ay;
    b = (ax >= ay) ? ay : ax;
    if (b == 0.0) return a;
    if (a > 0x1p450) a = a * 0x1p-600, b = b * 0x1p-600, sc = 0x1p600;
    else if (a < 0x1p-450) a = a * 0x1p600, b = b * 0x1p600, sc = 0x1p-600;
    dmi_two_prod(a, a, &ah, &al);
    dmi_two_prod(b, b, &bh, &bl);
    dmi_fast_two_sum(ah, bh, &sh, &se);
    sl = se + (al + bl);
    r = sqrt(sh);
    dmi_two_prod(r, r, &p, &pe);
    r = r + ((((sh - p) - pe) + sl) / (2.0 * r));
    return r * sc;
}

/* ---- Decimal literals ------------------------------------------------------------------------- */

static int dmi_digit(char ch) { return ch >= '0' && ch <= '9'; }

/* Clinger's fast path: a decimal M * 10^E with M < 10^15 < 2^53 and |E| <= 22 is one correctly rounded
 * multiplication or division of two exact doubles, hence the correctly rounded value. */
int dm_parse_decimal(const char *s, size_t len, double *out)
{
    size_t i = 0, int_end, frac_beg = 0, frac_end = 0, first = (size_t)-1, last = 0, n, pos;
    int64_t ev = 0, e;
    int eneg = 0;
    uint64_t m = 0;
    while (i < len && dmi_digit(s[i])) i++;
    if (i == 0) return DM_SYNTAX;
    int_end = i;
    if (i < len && s[i] == '.') {
        frac_beg = ++i;
        while (i < len && dmi_digit(s[i])) i++;
        if (i == frac_beg) return DM_SYNTAX;
        frac_end = i;
    }
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        size_t eb;
        i++;
        if (i < len && (s[i] == '+' || s[i] == '-')) eneg = s[i] == '-', i++;
        eb = i;
        for (; i < len && dmi_digit(s[i]); i++)
            if (ev < 1000000000000000LL) ev = ev * 10 + (s[i] - '0'); /* saturates: out of range anyway */
        if (i == eb) return DM_SYNTAX;
    }
    if (i != len) return DM_SYNTAX;
    /* The significand digits are s[0, int_end) followed by s[frac_beg, frac_end). Positions count
     * through both parts; find the first and last nonzero digit. */
    n = int_end + (frac_end - frac_beg);
    for (pos = 0; pos < n; pos++) {
        char ch = (pos < int_end) ? s[pos] : s[frac_beg + (pos - int_end)];
        if (ch != '0') {
            if (first == (size_t)-1) first = pos;
            last = pos;
        }
    }
    if (first == (size_t)-1) { /* the value is zero, whatever the exponent */
        *out = 0.0;
        return DM_OK;
    }
    if (last - first + 1 > 15) return DM_TOO_MANY_DIGITS;
    for (pos = first; pos <= last; pos++)
        m = m * 10 + (uint64_t)(((pos < int_end) ? s[pos] : s[frac_beg + (pos - int_end)]) - '0');
    /* value = m * 10^e with e = exponent - (digits after the last nonzero one, counted from the point) */
    e = (eneg ? -ev : ev) + (int64_t)int_end - (int64_t)last - 1;
    if (e > 22 || e < -22) return DM_OUT_OF_RANGE;
    *out = (e >= 0) ? (double)m * DMI_POW10[e] : (double)m / DMI_POW10[-e];
    return DM_OK;
}

/* ---- Display (informative, not part of the deterministic core) -------------------------------- */

/* Shortest round-trip decimal: the first precision p = 1..17 whose "%.*e" output strtod reads back to
 * the same bits (snprintf and strtod share the C locale's radix character, which is then ignored).
 * Rendering, like JavaScript: plain digits when 1e-7 < |x| < 1e21 (decimal exponent -7 < e < 21),
 * otherwise d[.ddd]e<exp> with no '+' and no leading zeros in the exponent. */
int dm_format(double x, char *buf)
{
    char tmp[40], dig[20];
    int p, nd = 0, e10 = 0, eneg = 0, o = 0, i;
    const char *t;
    if (dmi_is_nan(x)) {
        memcpy(buf, "nan", 4);
        return 3;
    }
    if (dmi_signbit(x)) buf[o++] = '-';
    if (dmi_is_inf(x) || x == 0.0) {
        memcpy(buf + o, (x == 0.0) ? "0" : "inf", (x == 0.0) ? 2 : 4);
        return o + ((x == 0.0) ? 1 : 3);
    }
    for (p = 1; p < 17; p++) {
        snprintf(tmp, sizeof tmp, "%.*e", p - 1, x);
        if (strtod(tmp, NULL) == x) break;
    }
    if (p == 17) snprintf(tmp, sizeof tmp, "%.16e", x);
    for (t = tmp; *t && *t != 'e' && *t != 'E'; t++)
        if (dmi_digit(*t) && nd < 17) dig[nd++] = *t;
    if (*t) t++;
    if (*t == '-' || *t == '+') eneg = *t++ == '-';
    for (; dmi_digit(*t); t++) e10 = e10 * 10 + (*t - '0');
    if (eneg) e10 = -e10;
    while (nd > 1 && dig[nd - 1] == '0') nd--;
    if (e10 < -6 || e10 >= 21) {
        buf[o++] = dig[0];
        if (nd > 1) {
            buf[o++] = '.';
            for (i = 1; i < nd; i++) buf[o++] = dig[i];
        }
        o += snprintf(buf + o, 8, "e%d", e10);
    } else if (e10 >= 0) {
        for (i = 0; i <= e10; i++) buf[o++] = (i < nd) ? dig[i] : '0';
        if (nd > e10 + 1) {
            buf[o++] = '.';
            for (i = e10 + 1; i < nd; i++) buf[o++] = dig[i];
        }
    } else {
        buf[o++] = '0', buf[o++] = '.';
        for (i = 0; i < -e10 - 1; i++) buf[o++] = '0';
        for (i = 0; i < nd; i++) buf[o++] = dig[i];
    }
    buf[o] = '\0';
    return o;
}

/* ---- Random numbers --------------------------------------------------------------------------- */

void dm_rng_seed(dm_rng *r, uint64_t seed) { r->state = seed; }

uint64_t dm_rng_next(dm_rng *r)
{
    uint64_t z = (r->state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

double dm_rng_unit(dm_rng *r) { return (double)(dm_rng_next(r) >> 11) * 0x1p-53; }

/* ---- Environment check ------------------------------------------------------------------------ */

/* Bitwise comparison: immune to flush-to-zero in comparisons and to NaN != NaN. */
static int dmi_is(double x, uint64_t bits) { return dmi_bits(x) == bits; }

int dm_check_environment(void)
{
    /* Operands come through volatile objects so nothing can be folded at compile time: each probe runs
     * on the hardware, compiled with the same flags as the rest of this file. */
    static volatile double v_tenth = 0.1, v_three = 3.0, v_m3tenth = -0.3, v_3tenth = 0.3, v_one = 1.0,
                           v_two = 2.0, v_half_ulp = 0x1p-53, v_3q_ulp = 0x1.8p-53, v_min = 0x1p-1022,
                           v_sub = 0x1p-1074, v_big = 0x1p1023, v_2p53 = 0x1p53, v_zero = 0.0, v_kat = 0.75;
    double tenth = v_tenth, three = v_three, one = v_one, two = v_two;
    double h = v_half_ulp, t = v_3q_ulp, mn = v_min, sub = v_sub, big = v_big, b53 = v_2p53, zero = v_zero;
    double inf = big * two, kat = v_kat, s, c;
    int bad = 0;

    /* Contraction: 0.1*3 - 0.3 is 2^-54 with the product rounded, 2^-55 if fused into an FMA. Every
     * shape a compiler fuses (a*b+c, c+a*b, a*b-c, c-a*b, a*b+c*d) is tried. Each probe reads its own
     * operands from the volatiles: a product shared between probes (after common-subexpression
     * elimination) has several uses, and some backends (x86) only fuse single-use products. */
    if (!dmi_is(v_tenth * v_three + v_m3tenth, 0x3C90000000000000ULL)) bad |= DM_ENV_CONTRACTION;
    if (!dmi_is(v_m3tenth + v_tenth * v_three, 0x3C90000000000000ULL)) bad |= DM_ENV_CONTRACTION;
    if (!dmi_is(v_tenth * v_three - v_3tenth, 0x3C90000000000000ULL)) bad |= DM_ENV_CONTRACTION;
    if (!dmi_is(v_3tenth - v_tenth * v_three, 0xBC90000000000000ULL)) bad |= DM_ENV_CONTRACTION;
    if (!dmi_is(v_tenth * v_three + v_m3tenth * v_one, 0x3C90000000000000ULL)) bad |= DM_ENV_CONTRACTION;

    /* Rounding to nearest, ties to even, in both directions and both tie cases. */
    if (!dmi_is(one + h, 0x3FF0000000000000ULL)) bad |= DM_ENV_ROUNDING;                  /* tie: down to even */
    if (!dmi_is((one + 0x1p-52) + h, 0x3FF0000000000002ULL)) bad |= DM_ENV_ROUNDING;      /* tie: up to even */
    if (!dmi_is(one + t, 0x3FF0000000000001ULL)) bad |= DM_ENV_ROUNDING;                  /* above half: up */
    if (!dmi_is(-one - t, 0xBFF0000000000001ULL)) bad |= DM_ENV_ROUNDING;                 /* ... and down */
    if (!dmi_is(-one - h, 0xBFF0000000000000ULL)) bad |= DM_ENV_ROUNDING;                 /* negative tie */
    if (!dmi_is(tenth + 0.2, 0x3FD3333333333334ULL)) bad |= DM_ENV_ROUNDING;              /* 0.1 + 0.2 */
    if (!dmi_is(one / three, 0x3FD5555555555555ULL)) bad |= DM_ENV_ROUNDING;
    if (!dmi_is(sqrt(two), 0x3FF6A09E667F3BCDULL)) bad |= DM_ENV_ROUNDING;

    /* Subnormals: produced (flush-to-zero) and consumed (denormals-are-zero). */
    if (!dmi_is(mn * 0.5, 0x0008000000000000ULL)) bad |= DM_ENV_FLUSH_TO_ZERO;
    if (!dmi_is((mn * 1.5) - mn, 0x0008000000000000ULL)) bad |= DM_ENV_FLUSH_TO_ZERO;
    if (!dmi_is(sub * 0x1p100, 0x0310000000000000ULL)) bad |= DM_ENV_FLUSH_TO_ZERO;
    if (!dmi_is(sub + sub, 0x0000000000000002ULL)) bad |= DM_ENV_FLUSH_TO_ZERO;

    /* Excess precision or range: both are exact in an 80-bit or wider evaluation format. */
    if (!dmi_is((one + h) - one, 0)) bad |= DM_ENV_EXCESS_PRECISION;
    if (!dmi_is((big * two) * 0.5, DMI_EXP)) bad |= DM_ENV_EXCESS_PRECISION;

    /* Value-changing optimisations that do not define __FAST_MATH__ (-ffp-model=fast,
     * -funsafe-math-optimizations, -fassociative-math, -freciprocal-math, -fno-signed-zeros, ...). */
    if (!dmi_is((b53 + one) - b53, 0)) bad |= DM_ENV_UNSAFE_MATH;                    /* reassociation */
    if (!dmi_is(three / 10.0, 0x3FD3333333333333ULL)) bad |= DM_ENV_UNSAFE_MATH;     /* x/10 -> x*0.1 */
    if (!dmi_is(0.0 - zero, 0)) bad |= DM_ENV_UNSAFE_MATH;                          /* 0 - x -> -x */
    if (!dmi_is((zero * -1.0) + 0.0, 0)) bad |= DM_ENV_UNSAFE_MATH;                 /* x + 0 -> x */
    if (!dmi_is(inf - inf, 0x7FF8000000000000ULL) && !dmi_is(inf - inf, 0xFFF8000000000000ULL))
        bad |= DM_ENV_UNSAFE_MATH; /* NaN arithmetic kept (either hardware default NaN) */
    /* Known answers through this file's own kernels: the correctly rounded values of cos 30deg, sin 0.75deg,
     * exp 0.75, log 0.75, atan(0.75) in degrees and 1.5^2.25 (all checked against mpmath). */
    dm_sincosd(kat * 40.0, &s, &c); /* 30 degrees */
    if (!dmi_is(s, 0x3FE0000000000000ULL) || !dmi_is(c, 0x3FEBB67AE8584CAAULL)) bad |= DM_ENV_UNSAFE_MATH;
    if (!dmi_is(dm_sind(kat), 0x3F8ACEB7C72CA0A8ULL)) bad |= DM_ENV_UNSAFE_MATH;
    if (!dmi_is(dm_exp(kat), 0x4000EF9DB467DCF8ULL)) bad |= DM_ENV_UNSAFE_MATH;
    if (!dmi_is(dm_log(kat), 0xBFD269621134DB92ULL)) bad |= DM_ENV_UNSAFE_MATH;
    if (!dmi_is(dm_atan2d(kat, one), 0x40426F58CE59E23CULL)) bad |= DM_ENV_UNSAFE_MATH;
    if (!dmi_is(dm_pow(kat * 2.0, kat * 3.0), 0x4003EB971CFB5F72ULL)) bad |= DM_ENV_UNSAFE_MATH;
    return bad;
}
