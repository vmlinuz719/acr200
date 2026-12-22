/*
 * Fused multiply-add for 80-bit extended floats: a * b + c, rounded once.
 *
 * The product of two 64-bit significands has up to 128 bits, so the exact
 * product and sum are worked out in a 256-bit integer, then handed to
 * SoftFloat's own rounding routine (softfloat_roundPackToExtF80), which
 * applies the rounding mode and raises inexact, underflow and overflow
 * exactly as its other extF80 operations do.
 *
 * NaNs, infinities and zeros are handled first, in the same order and with
 * the same results as SoftFloat's f64_mulAdd, using its x86 NaN rules
 * (softfloat_propagateNaNExtF80UI). This file needs SoftFloat's internal
 * headers: see the Makefile.
 */

#include "float80_multiply_add.h"

#include <stdbool.h>
#include <stdint.h>

#include "internals.h"
#include "specialize.h"

#define EXPONENT_BIAS 0x3FFF
#define MAXIMUM_EXPONENT 0x7FFF
#define INTEGER_BIT UINT64_C(0x8000000000000000)
#define FRACTION_BITS UINT64_C(0x7FFFFFFFFFFFFFFF)

/* ---- 256-bit unsigned integers -------------------------------------------- */

#define WIDE_PARTS 4
#define WIDE_BITS 256

typedef struct {
    uint64_t parts[WIDE_PARTS]; /* parts[0] is the least significant */
} wide_t;

static bool wide_is_zero(const wide_t *value)
{
    for (int index = 0; index < WIDE_PARTS; index++) {
        if (value->parts[index] != 0) {
            return false;
        }
    }
    return true;
}

/* -1, 0 or 1 as a is less than, equal to or greater than b. */
static int wide_compare(const wide_t *a, const wide_t *b)
{
    for (int index = WIDE_PARTS - 1; index >= 0; index--) {
        if (a->parts[index] != b->parts[index]) {
            return a->parts[index] < b->parts[index] ? -1 : 1;
        }
    }
    return 0;
}

/* a + b; the caller makes sure it cannot carry out of the top bit. */
static wide_t wide_add(const wide_t *a, const wide_t *b)
{
    wide_t sum;
    uint64_t carry = 0;
    for (int index = 0; index < WIDE_PARTS; index++) {
        uint64_t partial = a->parts[index] + carry;
        uint64_t carry_from_carry = partial < carry;
        sum.parts[index] = partial + b->parts[index];
        carry = carry_from_carry | (sum.parts[index] < partial);
    }
    return sum;
}

/* a - b, for a >= b. */
static wide_t wide_subtract(const wide_t *a, const wide_t *b)
{
    wide_t difference;
    uint64_t borrow = 0;
    for (int index = 0; index < WIDE_PARTS; index++) {
        uint64_t subtrahend = b->parts[index] + borrow;
        uint64_t borrow_from_borrow = subtrahend < borrow;
        difference.parts[index] = a->parts[index] - subtrahend;
        borrow = borrow_from_borrow | (a->parts[index] < subtrahend);
    }
    return difference;
}

static unsigned wide_leading_zeros(const wide_t *value)
{
    unsigned count = 0;
    for (int index = WIDE_PARTS - 1; index >= 0; index--) {
        uint64_t part = value->parts[index];
        if (part == 0) {
            count += 64;
            continue;
        }
        while ((part & INTEGER_BIT) == 0) {
            part <<= 1;
            count++;
        }
        return count;
    }
    return count;
}

/* value << distance, for distance < 256. */
static wide_t wide_shift_left(const wide_t *value, unsigned distance)
{
    wide_t shifted = { { 0 } };
    unsigned part_distance = distance / 64;
    unsigned bit_distance = distance % 64;
    for (int index = WIDE_PARTS - 1; index >= (int)part_distance; index--) {
        int source = index - (int)part_distance;
        uint64_t part = value->parts[source] << bit_distance;
        if (bit_distance != 0 && source > 0) {
            part |= value->parts[source - 1] >> (64 - bit_distance);
        }
        shifted.parts[index] = part;
    }
    return shifted;
}

/*
 * value >> distance, any distance, "jamming": if any 1 bit is shifted out,
 * the lowest bit of the result is set, so rounding still sees that the
 * value was not exact.
 */
static wide_t wide_shift_right_jam(const wide_t *value, unsigned distance)
{
    if (distance == 0) {
        return *value;
    }

    wide_t shifted = { { 0 } };
    bool lost_bits;
    if (distance >= WIDE_BITS) {
        lost_bits = !wide_is_zero(value);
    } else {
        unsigned part_distance = distance / 64;
        unsigned bit_distance = distance % 64;
        for (int index = 0; index + (int)part_distance < WIDE_PARTS; index++) {
            int source = index + (int)part_distance;
            uint64_t part = value->parts[source] >> bit_distance;
            if (bit_distance != 0 && source + 1 < WIDE_PARTS) {
                part |= value->parts[source + 1] << (64 - bit_distance);
            }
            shifted.parts[index] = part;
        }
        wide_t restored = wide_shift_left(&shifted, distance);
        lost_bits = wide_compare(&restored, value) != 0;
    }
    if (lost_bits) {
        shifted.parts[0] |= 1;
    }
    return shifted;
}

/* The 128-bit product of two 64-bit numbers, from 32-bit halves. */
static void multiply_64_by_64(uint64_t a, uint64_t b, uint64_t *high, uint64_t *low)
{
    uint64_t a_low = a & 0xFFFFFFFFu;
    uint64_t a_high = a >> 32;
    uint64_t b_low = b & 0xFFFFFFFFu;
    uint64_t b_high = b >> 32;

    uint64_t low_by_low = a_low * b_low;
    uint64_t low_by_high = a_low * b_high;
    uint64_t high_by_low = a_high * b_low;
    uint64_t high_by_high = a_high * b_high;

    uint64_t middle = (low_by_low >> 32) + (low_by_high & 0xFFFFFFFFu) + (high_by_low & 0xFFFFFFFFu);
    *low = (middle << 32) | (low_by_low & 0xFFFFFFFFu);
    *high = high_by_high + (low_by_high >> 32) + (high_by_low >> 32) + (middle >> 32);
}

/* ---- Exact values ----------------------------------------------------------- */

/* A nonzero finite number: (-1)^negative * magnitude * 2^scale. */
typedef struct {
    bool negative;
    wide_t magnitude;
    int32_t scale;
} exact_value_t;

/* The magnitude's top bit is put at bit 254, leaving one bit for a carry. */
#define NORMAL_LEADING_ZEROS 1

static void normalize(exact_value_t *value)
{
    int32_t shift = (int32_t)wide_leading_zeros(&value->magnitude) - NORMAL_LEADING_ZEROS;
    if (shift > 0) {
        value->magnitude = wide_shift_left(&value->magnitude, (unsigned)shift);
    } else if (shift < 0) {
        value->magnitude = wide_shift_right_jam(&value->magnitude, (unsigned)-shift);
    }
    value->scale -= shift;
}

/* An exponent field of 0 (zero or denormal) means the same scale as 1. */
static int32_t effective_exponent(uint_fast16_t sign_and_exponent)
{
    int32_t exponent = sign_and_exponent & MAXIMUM_EXPONENT;
    return exponent == 0 ? 1 : exponent;
}

/* a * b exactly, for finite a and b with nonzero significands. */
static exact_value_t exact_product(extFloat80_t a, extFloat80_t b)
{
    exact_value_t product = { 0 };
    product.negative = signExtF80UI64(a.signExp) != signExtF80UI64(b.signExp);
    /* significand * 2^(exponent - bias - 63) each; the 128 bits go at the top of the 256. */
    multiply_64_by_64(a.signif, b.signif, &product.magnitude.parts[3], &product.magnitude.parts[2]);
    product.scale = effective_exponent(a.signExp) + effective_exponent(b.signExp)
                    - 2 * EXPONENT_BIAS - 126 - 128;
    normalize(&product);
    return product;
}

/* c exactly, for finite c with a nonzero significand. */
static exact_value_t exact_value_of(extFloat80_t c)
{
    exact_value_t value = { 0 };
    value.negative = signExtF80UI64(c.signExp);
    value.magnitude.parts[3] = c.signif;
    value.scale = effective_exponent(c.signExp) - EXPONENT_BIAS - 63 - 192;
    normalize(&value);
    return value;
}

static extFloat80_t make_float80(uint_fast16_t sign_and_exponent, uint_fast64_t significand)
{
    extFloat80_t result;
    result.signExp = (uint16_t)sign_and_exponent;
    result.signif = significand;
    return result;
}

static extFloat80_t zero_of_sign(bool negative)
{
    return make_float80(packToExtF80UI64(negative, 0), 0);
}

/* x - x gives +0, or -0 when rounding toward minus infinity (IEEE 754). */
static extFloat80_t cancelled_zero(void)
{
    return zero_of_sign(softfloat_roundingMode == softfloat_round_min);
}

/* Round an exact value to the nearest float80, as the rounding mode says. */
static extFloat80_t round_exact_value(const exact_value_t *value)
{
    /* Put the leading 1 at bit 255: the top 64 bits are the significand and
       the rest, jammed into 64 bits, tell the rounding what lies below. */
    unsigned leading_zeros = wide_leading_zeros(&value->magnitude);
    wide_t normalized = wide_shift_left(&value->magnitude, leading_zeros);
    uint64_t significand = normalized.parts[3];
    uint64_t below = normalized.parts[2];
    if (normalized.parts[1] != 0 || normalized.parts[0] != 0) {
        below |= 1;
    }

    /* The value is significand * 2^(scale - leading_zeros + 192); SoftFloat
       wants significand * 2^(exponent - bias - 63). */
    int32_t exponent = value->scale - (int32_t)leading_zeros + 192 + EXPONENT_BIAS + 63;
    return softfloat_roundPackToExtF80(value->negative, exponent, significand, below, 80);
}

/* Add two exact values and round the sum once. */
static extFloat80_t add_and_round(exact_value_t first, exact_value_t second)
{
    /* Make `larger` the one with the larger magnitude. Both are normalized,
       so the larger scale has the larger magnitude. */
    exact_value_t larger = first;
    exact_value_t smaller = second;
    bool swap = second.scale > first.scale
                || (second.scale == first.scale && wide_compare(&second.magnitude, &first.magnitude) > 0);
    if (swap) {
        larger = second;
        smaller = first;
    }

    /*
     * Line up the smaller one. A product has at most 128 significant bits,
     * so a shift of up to 126 loses nothing. A longer one may lose bits into
     * the jam bit, but then the smaller value is below 2^-126 of the
     * larger, so a subtraction can cancel at most one leading bit, and far
     * more than the 64 bits kept are left exact.
     */
    int64_t distance = (int64_t)larger.scale - smaller.scale;
    unsigned shift = distance > WIDE_BITS ? WIDE_BITS : (unsigned)distance;
    wide_t aligned = wide_shift_right_jam(&smaller.magnitude, shift);

    exact_value_t sum = larger;
    if (larger.negative == smaller.negative) {
        sum.magnitude = wide_add(&larger.magnitude, &aligned);
    } else {
        sum.magnitude = wide_subtract(&larger.magnitude, &aligned);
        if (wide_is_zero(&sum.magnitude)) {
            return cancelled_zero();
        }
    }

    return round_exact_value(&sum);
}

/* ---- The operation ----------------------------------------------------------- */

static bool is_nan(extFloat80_t value)
{
    return isNaNExtF80UI(value.signExp, value.signif);
}

static extFloat80_t propagate_nan(extFloat80_t first, extFloat80_t second)
{
    struct uint128 bits = softfloat_propagateNaNExtF80UI(first.signExp, first.signif,
                                                          second.signExp, second.signif);
    return make_float80(bits.v64, bits.v0);
}

/*
 * The product is infinite (one factor is infinity, the other `other_factor`).
 * Infinity times zero, and infinity minus infinity, are invalid.
 */
static extFloat80_t infinite_product(bool product_negative, extFloat80_t other_factor, extFloat80_t c)
{
    bool other_factor_is_zero = (other_factor.signExp & MAXIMUM_EXPONENT) == 0 && other_factor.signif == 0;
    if (!other_factor_is_zero) {
        extFloat80_t infinity = make_float80(packToExtF80UI64(product_negative, MAXIMUM_EXPONENT), INTEGER_BIT);
        if ((c.signExp & MAXIMUM_EXPONENT) != MAXIMUM_EXPONENT) {
            return infinity;
        }
        if (is_nan(c)) {
            return propagate_nan(infinity, c);
        }
        if (product_negative == signExtF80UI64(c.signExp)) {
            return infinity;
        }
    }
    softfloat_raiseFlags(softfloat_flag_invalid);
    extFloat80_t default_nan = make_float80(defaultNaNExtF80UI64, defaultNaNExtF80UI0);
    return propagate_nan(default_nan, c);
}

extFloat80_t float80_multiply_add(extFloat80_t a, extFloat80_t b, extFloat80_t c)
{
    bool product_negative = signExtF80UI64(a.signExp) != signExtF80UI64(b.signExp);
    bool a_is_special = (a.signExp & MAXIMUM_EXPONENT) == MAXIMUM_EXPONENT;
    bool b_is_special = (b.signExp & MAXIMUM_EXPONENT) == MAXIMUM_EXPONENT;
    bool c_is_special = (c.signExp & MAXIMUM_EXPONENT) == MAXIMUM_EXPONENT;

    /* NaNs and infinities, in the order SoftFloat's f64_mulAdd checks them. */
    if (a_is_special) {
        if (is_nan(a) || is_nan(b)) {
            return propagate_nan(propagate_nan(a, b), c);
        }
        return infinite_product(product_negative, b, c);
    }
    if (b_is_special) {
        if (is_nan(b)) {
            return propagate_nan(propagate_nan(a, b), c);
        }
        return infinite_product(product_negative, a, c);
    }
    if (c_is_special) {
        if (is_nan(c)) {
            return propagate_nan(zero_of_sign(false), c);
        }
        return c;
    }

    /* A zero product leaves c, except that zeros of opposite signs cancel. */
    bool c_is_zero = c.signif == 0;
    if (a.signif == 0 || b.signif == 0) {
        if (c_is_zero && product_negative != signExtF80UI64(c.signExp)) {
            return cancelled_zero();
        }
        return c;
    }

    exact_value_t product = exact_product(a, b);
    if (c_is_zero) {
        return round_exact_value(&product);
    }
    return add_and_round(product, exact_value_of(c));
}
