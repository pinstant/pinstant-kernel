/* ARMv7 lacks the ARMv8 floating-point integral rounding instructions. */
#include <stdint.h>
double trunc(double x) {
    union {double d;uint64_t b;} v={x};
    int exponent=(int)((v.b>>52)&2047)-1023;
    if(exponent<0) v.b&=1ull<<63;
    else if(exponent<52) v.b&=~((1ull<<(52-exponent))-1);
    return v.d;
}
double floor(double x) {double t=trunc(x);return t>x?t-1:t;}
double ceil(double x) {double t=trunc(x);return t<x?t+1:t;}
double round(double x) {return trunc(x+(x<0?-0.5:0.5));}
float floorf(float x) {return floor(x);}
float ceilf(float x) {return ceil(x);}
long lrintf(float x) {return (long)round(x);}
