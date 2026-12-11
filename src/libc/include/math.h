// math.h - freestanding libc subset (GPL-2.0-or-later). Double precision, accurate to
// a few ulp - plenty for a game engine.
#ifndef _MATH_H
#define _MATH_H
#define M_PI 3.14159265358979323846
#define HUGE_VAL __builtin_huge_val()
#define INFINITY __builtin_inff()
#define NAN __builtin_nanf("")
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
// sqrt/sqrtf: FSQRT directly. __builtin_sqrtf with math errno on (clang's
// default) falls back to calling "sqrtf" by name for a negative argument,
// which is this same wrapper: the self-call compiled to "b ." and hung the
// Pi (agent F, glassptr.c). build.sh also passes -fno-math-errno (agent E).
#if defined(__aarch64__)
static inline double sqrt(double x)  { double r; __asm__("fsqrt %d0, %d1" : "=w"(r) : "w"(x)); return r; }
static inline float  sqrtf(float x)  { float r; __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x)); return r; }
#else
static inline double sqrt(double x)  { return __builtin_sqrt(x); }
static inline float  sqrtf(float x)  { return __builtin_sqrtf(x); }
#endif
static inline double fabs(double x)  { return __builtin_fabs(x); }
static inline float  fabsf(float x)  { return __builtin_fabsf(x); }
static inline double floor(double x) { return __builtin_floor(x); }
static inline float  floorf(float x) { return __builtin_floorf(x); }
static inline double ceil(double x)  { return __builtin_ceil(x); }
static inline float  ceilf(float x)  { return __builtin_ceilf(x); }
static inline float  fminf(float a, float b) { return a < b ? a : b; }
static inline float  fmaxf(float a, float b) { return a > b ? a : b; }
static inline double trunc(double x) { return __builtin_trunc(x); }
static inline double round(double x) { return __builtin_round(x); }
double sin(double x);
double cos(double x);
double tan(double x);
double asin(double x);
double acos(double x);
double atan(double x);
double atan2(double y, double x);
double exp(double x);
double log(double x);
double log10(double x);
double pow(double x, double y);
double fmod(double x, double y);
static inline float sinf(float x)  { return (float)sin(x); }
static inline float cosf(float x)  { return (float)cos(x); }
static inline float tanf(float x)  { return (float)tan(x); }
static inline float atan2f(float y, float x) { return (float)atan2(y, x); }
static inline float powf(float x, float y) { return (float)pow(x, y); }
// lrintf: round to nearest, ties to even (FCVTNS = the default FPCR mode) (agent E, faad2).
#if defined(__aarch64__)
static inline long lrintf(float x) { long r; __asm__("fcvtns %x0, %s1" : "=r"(r) : "w"(x)); return r; }
#else
static inline long lrintf(float x) { return __builtin_lrintf(x); }
#endif
#endif
