/* dmath: deterministic arithmetic for PLOB3D.
 *
 * Every function here returns the same binary64 bits on every conforming platform. They are built
 * only from IEEE 754 binary64 addition, subtraction, multiplication, division and square root
 * (each correctly rounded, round-to-nearest-even, never fused), evaluated in the fixed order that
 * spec/numerics.md gives. No function calls the C math library except where noted as exact
 * (fabs, sqrt), and none depends on the floating-point environment beyond the defaults checked by
 * dm_check_environment().
 *
 * Angles are in degrees: the format speaks degrees, and reducing degrees modulo 360 is exact, so
 * dm_sind(90) is exactly 1 and dm_cosd(90) exactly 0.
 */
#ifndef PLOB_DMATH_H
#define PLOB_DMATH_H

#include <stddef.h>
#include <stdint.h>

#ifndef PLOB_INTERNAL
#define PLOB_INTERNAL
#endif

/* Exact operations (IEEE 754 requires these to be exact or correctly rounded). */
PLOB_INTERNAL double dm_sqrt(double x);   /* correctly rounded; NaN for x < 0 */
PLOB_INTERNAL double dm_abs(double x);
PLOB_INTERNAL double dm_floor(double x);
PLOB_INTERNAL double dm_ceil(double x);
PLOB_INTERNAL double dm_trunc(double x);
PLOB_INTERNAL double dm_round(double x);  /* half away from zero */
PLOB_INTERNAL double dm_fmod(double x, double y); /* exact remainder, sign of x */
PLOB_INTERNAL double dm_min(double a, double b); /* a if a <= b else b; NaN never reaches here */
PLOB_INTERNAL double dm_max(double a, double b);

/* Trigonometry in degrees. Exact at multiples of 90 degrees (and sind/cosd at multiples of 30
 * give exactly +-0.5 where the true value is +-0.5). Error below 1 ulp elsewhere. */
PLOB_INTERNAL double dm_sind(double deg);
PLOB_INTERNAL double dm_cosd(double deg);
PLOB_INTERNAL void dm_sincosd(double deg, double *s, double *c); /* same bits as dm_sind/dm_cosd */
PLOB_INTERNAL double dm_tand(double deg);  /* +-inf is never returned: tand(90) is a domain error, NaN */
PLOB_INTERNAL double dm_asind(double x);   /* [-90, 90]; NaN outside [-1, 1] */
PLOB_INTERNAL double dm_acosd(double x);   /* [0, 180] */
PLOB_INTERNAL double dm_atand(double x);   /* [-90, 90]: +-90 for +-inf and |x| above about 2^53 */
PLOB_INTERNAL double dm_atan2d(double y, double x); /* (-180, 180]; atan2d(0, 0) = 0 */

/* Exponentials. */
PLOB_INTERNAL double dm_exp(double x);
PLOB_INTERNAL double dm_log(double x);     /* natural log; NaN for x < 0, -inf for 0 */
PLOB_INTERNAL double dm_pow(double x, double y); /* see spec/numerics.md for the defined cases */
PLOB_INTERNAL double dm_hypot(double x, double y); /* sqrt(x*x + y*y) as defined in the spec */

/* Decimal literal -> binary64, correctly rounded. Accepts the PLOB3D number syntax:
 *   digits [ '.' digits ] [ ('e'|'E') ['+'|'-'] digits ]   (no sign, no leading '.')
 * Returns DM_OK, or an error when the literal has more than 15 significant digits or its value
 * needs a power of ten outside 10^-22 .. 10^22 after removing trailing zeros (both keep the
 * conversion exact with one IEEE operation; see spec/numerics.md). */
enum { DM_OK = 0, DM_SYNTAX = 1, DM_TOO_MANY_DIGITS = 2, DM_OUT_OF_RANGE = 3 };
PLOB_INTERNAL int dm_parse_decimal(const char *s, size_t len, double *out);

/* Shortest decimal string that dm_parse_decimal (or any correctly rounding parser) reads back to
 * the same bits, e.g. 0.1 -> "0.1", 1e21 -> "1e21", -0.0 -> "-0", NaN -> "nan", inf -> "inf".
 * Writes at most 32 bytes including the terminator; returns the length. */
PLOB_INTERNAL int dm_format(double x, char *buf);

/* PCG-free, spec-defined PRNG: SplitMix64. Pure integer arithmetic. */
typedef struct dm_rng { uint64_t state; } dm_rng;
PLOB_INTERNAL void dm_rng_seed(dm_rng *r, uint64_t seed);
PLOB_INTERNAL uint64_t dm_rng_next(dm_rng *r);
PLOB_INTERNAL double dm_rng_unit(dm_rng *r);   /* [0, 1): (next >> 11) * 2^-53, exact */

/* Checks that the floating-point environment and the compiled code behave as binary64 with
 * round-to-nearest-even, no contraction into fused multiply-add, no flush of subnormals to zero.
 * Returns 0 when conforming, else a bitmask of DM_ENV_* problems. Cheap; the engine calls it
 * before every run. DM_ENV_UNSAFE_MATH: value-changing optimisations (reassociation, x/c -> x*(1/c),
 * signed-zero or NaN assumptions) or a known-answer self-test of this module failed. */
enum { DM_ENV_CONTRACTION = 1, DM_ENV_ROUNDING = 2, DM_ENV_FLUSH_TO_ZERO = 4, DM_ENV_EXCESS_PRECISION = 8,
       DM_ENV_UNSAFE_MATH = 16 };
PLOB_INTERNAL int dm_check_environment(void);

#endif
