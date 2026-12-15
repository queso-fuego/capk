#ifndef _CAPK_MATH_H
#define _CAPK_MATH_H
#define M_E 2.7182818284590452354
#define M_LN2 0.69314718055994530942
#define M_LN10 2.30258509299404568402
#define M_PI 3.14159265358979323846
#define M_PI_2 1.57079632679489661923
#define M_PI_4 0.78539816339744830962
#define M_1_PI 0.31830988618379067154
#define M_2_PI 0.63661977236758134308
#define M_SQRT2 1.41421356237309504880
#define M_SQRT1_2 0.70710678118654752440
#define HUGE_VAL __builtin_huge_val()
#define HUGE_VALF __builtin_huge_valf()
#define INFINITY __builtin_inff()
#define NAN __builtin_nanf("")
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
#define __capk_m1(n) double n(double); float n##f(float);
#define __capk_m2(n) double n(double, double); float n##f(float, float);
__capk_m1(sqrt) __capk_m1(cbrt) __capk_m1(fabs)
__capk_m1(sin) __capk_m1(cos) __capk_m1(tan) __capk_m1(asin) __capk_m1(acos) __capk_m1(atan)
__capk_m1(sinh) __capk_m1(cosh) __capk_m1(tanh)
__capk_m1(exp) __capk_m1(exp2) __capk_m1(log) __capk_m1(log2) __capk_m1(log10)
__capk_m1(floor) __capk_m1(ceil) __capk_m1(round) __capk_m1(trunc)
__capk_m2(atan2) __capk_m2(pow) __capk_m2(fmod) __capk_m2(hypot) __capk_m2(fmin) __capk_m2(fmax)
long lround(double x);
long lroundf(float x);
/* both at once (a GNU extension Bionic has): compilers call these for sin and cos of the same
   angle, whether or not they are declared */
void sincos(double x, double *s, double *c);
void sincosf(float x, float *s, float *c);
#undef __capk_m1
#undef __capk_m2
#endif
