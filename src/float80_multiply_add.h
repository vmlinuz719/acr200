#ifndef ACR200_FLOAT80_MULTIPLY_ADD_H
#define ACR200_FLOAT80_MULTIPLY_ADD_H

#include "softfloat.h"

/*
 * a * b + c on 80-bit extended floats with a single rounding, as SoftFloat's
 * f32_mulAdd and f64_mulAdd do for the smaller formats (SoftFloat 3e has no
 * extF80 version). Follows SoftFloat's current rounding mode and raises its
 * exception flags; the result is rounded to the full 64-bit significand.
 */
extFloat80_t float80_multiply_add(extFloat80_t a, extFloat80_t b, extFloat80_t c);

#endif
