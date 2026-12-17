#include <stdint.h>
#include <string.h>
#include <stddef.h>
void __aeabi_memclr(void*d,size_t n){memset(d,0,n);}
void __aeabi_memset(void*d,size_t n,int c){memset(d,c,n);}
void __aeabi_memcpy(void*d,const void*s,size_t n){memcpy(d,s,n);}
void __aeabi_memmove(void*d,const void*s,size_t n){memmove(d,s,n);}
#define ALIASES(f) extern __typeof__(f) f##4 __attribute__((alias(#f))); extern __typeof__(f) f##8 __attribute__((alias(#f)));
ALIASES(__aeabi_memclr)
ALIASES(__aeabi_memset)
ALIASES(__aeabi_memcpy)
ALIASES(__aeabi_memmove)
double floor(double x){if(!(x<0x1p52 && x> -0x1p52))return x;double t=(double)(int64_t)x;return t-(t>x);}
double ceil(double x){return -floor(-x);}
float floorf(float x){if(!(x<0x1p23f&&x> -0x1p23f))return x;float t=(int)x;return t-(t>x);}
float ceilf(float x){return -floorf(-x);}
double trunc(double x){return x<0?ceil(x):floor(x);}
double round(double x){return x<0?ceil(x-.5):floor(x+.5);}
double __aeabi_ul2d(uint64_t x){return (double)(uint32_t)(x>>32)*4294967296.0+(double)(uint32_t)x;}
double __aeabi_l2d(int64_t x){return x<0?-__aeabi_ul2d(0-(uint64_t)x):__aeabi_ul2d(x);}
float __aeabi_ul2f(uint64_t x){return (float)__aeabi_ul2d(x);}
float __aeabi_l2f(int64_t x){return (float)__aeabi_l2d(x);}
uint64_t __aeabi_d2ulz(double x){
    if(!(x>0))return 0;
    if(x>=0x1p64)return UINT64_MAX;
    uint32_t h=(uint32_t)(x*0x1p-32);
    return ((uint64_t)h<<32)|(uint32_t)(x-h*0x1p32);
}
int64_t __aeabi_d2lz(double x){return x<0?(int64_t)(0-__aeabi_d2ulz(-x)):(int64_t)__aeabi_d2ulz(x);}
uint64_t __aeabi_f2ulz(float x){return __aeabi_d2ulz(x);}
int64_t __aeabi_f2lz(float x){return __aeabi_d2lz(x);}
extern double exp(double);
float expf(float x){return exp(x);}
int *__errno_location(void){static int error;return &error;}
