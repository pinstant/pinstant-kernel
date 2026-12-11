/* libc shim for the doomgeneric engine (bare-metal).
 * DOOM mostly uses fixed-point math (tables.c); the few real
 * floating-point calls are provided by the host libm or a small
 * soft-float fallback in heap.c. */
#ifndef SHIM_MATH_H
#define SHIM_MATH_H

#ifdef HOST
#include_next <math.h>
#else

double sqrt(double x);
double sin(double x);
double cos(double x);
double tan(double x);
double atan(double x);
double atan2(double y, double x);
double pow(double x, double y);
double exp(double x);
double log(double x);
double log10(double x);
double floor(double x);
double ceil(double x);
double fabs(double x);
double fmod(double x, double y);
double fmin(double x, double y);
double fmax(double x, double y);
double round(double x);
double trunc(double x);
double rint(double x);
double modf(double x, double *iptr);
float  sqrtf(float x);
float  sinf(float x);
float  cosf(float x);
float  tanf(float x);
float  atanf(float x);
float  atan2f(float y, float x);
float  powf(float x, float y);
float  expf(float x);
float  logf(float x);
float  floorf(float x);
float  fabsf(float x);
float  fmodf(float x, float y);

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#endif
#endif
