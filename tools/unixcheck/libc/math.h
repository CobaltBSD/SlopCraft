/* tools/unixcheck/libc: declarations only (see README) */
#ifndef SC_STUB_MATH_H
#define SC_STUB_MATH_H
#define NAN (__builtin_nanf(""))
#define INFINITY (__builtin_inff())
#define HUGE_VAL (__builtin_huge_val())
#define M_PI 3.14159265358979323846
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
double sqrt(double); float sqrtf(float);
double sin(double); float sinf(float);
double cos(double); float cosf(float);
double tan(double); float tanf(float);
double asin(double); float asinf(float);
double acos(double); float acosf(float);
double atan(double); float atanf(float);
double exp(double); float expf(float);
double log(double); float logf(float);
double log10(double); float log10f(float);
double log2(double); float log2f(float);
double floor(double); float floorf(float);
double ceil(double); float ceilf(float);
double fabs(double); float fabsf(float);
double round(double); float roundf(float);
double trunc(double); float truncf(float);
double rint(double); float rintf(float);
double nearbyint(double); float nearbyintf(float);
double cbrt(double); float cbrtf(float);
double expm1(double); float expm1f(float);
double log1p(double); float log1pf(float);
double sinh(double); float sinhf(float);
double cosh(double); float coshf(float);
double tanh(double); float tanhf(float);
double atan2(double, double); float atan2f(float, float);
double pow(double, double); float powf(float, float);
double fmod(double, double); float fmodf(float, float);
double fmin(double, double); float fminf(float, float);
double fmax(double, double); float fmaxf(float, float);
double hypot(double, double); float hypotf(float, float);
double copysign(double, double); float copysignf(float, float);
long lrint(double); long lrintf(float); long lround(double); long lroundf(float);
double ldexp(double, int); double frexp(double, int *); double modf(double, double *);
#endif
