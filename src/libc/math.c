// math.c - freestanding libc: transcendental functions (GPL-2.0-or-later).
//
// Straightforward range reduction + Taylor/atanh series, accurate to a few
// ulp over the ranges a game uses (sqrt/floor/ceil/fabs are compiler
// builtins in math.h: single AArch64 instructions).

#include <math.h>
#include <stdint.h>

static const double PIO2_1 = 1.57079632673412561417e+00;   // first 33 bits of pi/2
static const double PIO2_2 = 6.07710050650619224932e-11;   // next 33 bits
static const double PIO2_3 = 2.02226624879595063154e-21;   // the rest
static const double INVPIO2 = 6.36619772367581382433e-01;

static double ksin(double x)         // |x| <= pi/4
{
    double z = x * x;
    return x * (1 + z * (-1.0 / 6 + z * (1.0 / 120 + z * (-1.0 / 5040 + z * (1.0 / 362880 +
           z * (-1.0 / 39916800 + z * (1.0 / 6227020800.0 + z * (-1.0 / 1307674368000.0))))))));
}
static double kcos(double x)
{
    double z = x * x;
    return 1 + z * (-0.5 + z * (1.0 / 24 + z * (-1.0 / 720 + z * (1.0 / 40320 + z * (-1.0 / 3628800 +
           z * (1.0 / 479001600.0 + z * (-1.0 / 87178291200.0)))))));
}
static double reduce(double x, int *q)
{
    double k = __builtin_floor(x * INVPIO2 + 0.5);
    *q = (int)(long)k;
    return ((x - k * PIO2_1) - k * PIO2_2) - k * PIO2_3;
}

double sin(double x)
{
    if (isnan(x) || isinf(x)) return NAN;
    int q;
    double r = reduce(x, &q);
    switch (q & 3) {
    case 0:  return ksin(r);
    case 1:  return kcos(r);
    case 2:  return -ksin(r);
    default: return -kcos(r);
    }
}

double cos(double x)
{
    if (isnan(x) || isinf(x)) return NAN;
    int q;
    double r = reduce(x, &q);
    switch (q & 3) {
    case 0:  return kcos(r);
    case 1:  return -ksin(r);
    case 2:  return -kcos(r);
    default: return ksin(r);
    }
}

double tan(double x) { return sin(x) / cos(x); }

// atan for |x| <= tan(pi/8): series
static double katan(double x)
{
    double z = x * x, s = 0, p = x;
    // sum (-1)^n x^(2n+1)/(2n+1), 0.1716^n convergence: 22 terms ~ 1e-17
    for (int n = 0; n < 22; n++) {
        s += (n & 1 ? -p : p) / (2 * n + 1);
        p *= z;
    }
    return s;
}

double atan(double x)
{
    if (isnan(x)) return x;
    int neg = x < 0;
    if (neg) x = -x;
    double r;
    if (x > 2.414213562373095)            // tan(3pi/8)
        r = M_PI / 2 - katan(1 / x);
    else if (x > 0.4142135623730950)      // tan(pi/8)
        r = M_PI / 4 + katan((x - 1) / (x + 1));
    else
        r = katan(x);
    return neg ? -r : r;
}

double atan2(double y, double x)
{
    if (isnan(x) || isnan(y)) return NAN;
    if (x == 0) {
        if (y > 0) return M_PI / 2;
        if (y < 0) return -M_PI / 2;
        return 0;
    }
    double a = atan(y / x);
    if (x > 0) return a;
    return y >= 0 ? a + M_PI : a - M_PI;
}

double asin(double x) { return atan2(x, sqrt((1 - x) * (1 + x))); }
double acos(double x) { return atan2(sqrt((1 - x) * (1 + x)), x); }

static const double LN2 = 6.93147180559945286227e-01;

double exp(double x)
{
    if (isnan(x)) return x;
    if (x > 709.7) return HUGE_VAL;
    if (x < -745) return 0;
    double k = __builtin_floor(x / LN2 + 0.5);
    double r = x - k * LN2;
    double s = 1, t = 1;
    for (int n = 1; n < 16; n++) { t *= r / n; s += t; }
    // scale by 2^k (k in [-1075, 1024]): two steps to stay in range
    int ki = (int)k;
    int k1 = ki / 2, k2 = ki - k1;
    union { double d; uint64_t u; } a, b;
    a.u = (uint64_t)(1023 + k1) << 52;
    b.u = (uint64_t)(1023 + k2) << 52;
    return s * a.d * b.d;
}

double log(double x)
{
    if (isnan(x) || x < 0) return NAN;
    if (x == 0) return -HUGE_VAL;
    if (isinf(x)) return x;
    union { double d; uint64_t u; } v = { x };
    int e = (int)((v.u >> 52) & 0x7ff);
    if (e == 0) {                       // subnormal: normalise
        v.d = x * 18014398509481984.0;  // 2^54
        e = (int)((v.u >> 52) & 0x7ff) - 54;
    }
    e -= 1023;
    v.u = (v.u & 0x000fffffffffffffULL) | 0x3ff0000000000000ULL;   // m in [1,2)
    double m = v.d;
    if (m > 1.4142135623730951) { m *= 0.5; e++; }
    double s = (m - 1) / (m + 1), z = s * s, t = s, sum = 0;
    for (int n = 0; n < 12; n++) { sum += t / (2 * n + 1); t *= z; }
    return 2 * sum + e * LN2;
}

double log10(double x) { return log(x) * 0.43429448190325182765; }

double pow(double x, double y)
{
    if (y == 0) return 1;
    if (isnan(x) || isnan(y)) return NAN;
    if (x == 0) return y > 0 ? 0 : HUGE_VAL;
    if (x < 0) {
        double yi = __builtin_trunc(y);
        if (yi != y) return NAN;
        double r = exp(y * log(-x));
        return ((long)yi & 1) ? -r : r;
    }
    return exp(y * log(x));
}

double fmod(double x, double y)
{
    if (y == 0) return NAN;
    return x - __builtin_trunc(x / y) * y;
}
