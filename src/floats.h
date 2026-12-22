/*
 * floats.h - Conversion between floating-point values in memory and
 * Berkeley SoftFloat's types.
 *
 * Floats are IEEE 754 and, like every multi-word value, stored least
 * significant word first:
 *   float32  2 words: the 32-bit pattern
 *   float64  4 words: the 64-bit pattern
 *   float80  5 words, x87 layout: words 0-3 hold the 64-bit significand
 *            (explicit integer bit included), word 4 holds the sign and
 *            15-bit exponent
 */
#ifndef FLOATS_H
#define FLOATS_H

#include "softfloat.h"
#include "acr200.h"

#define FLOAT32_WORDS 2
#define FLOAT64_WORDS 4
#define FLOAT80_WORDS 5

float32_t float32_from_words(const word_t *words);
void float32_to_words(float32_t value, word_t *words);

float64_t float64_from_words(const word_t *words);
void float64_to_words(float64_t value, word_t *words);

extFloat80_t float80_from_words(const word_t *words);
void float80_to_words(extFloat80_t value, word_t *words);

/* ---- Arithmetic on floats stored as words ----
 *
 * Floats are identified by their tag (TAG_FLOAT_32, _64 or _80) and passed
 * as words in memory order. All operations follow the math control
 * register (MCR) of the calling CPU: call float_operation_begin() first,
 * then the operations, then float_operation_end().
 */

typedef enum {
    FLOAT_ADD,
    FLOAT_MULTIPLY,
    FLOAT_DIVIDE,
    FLOAT_REMAINDER, /* IEEE remainder: the quotient rounded to nearest, ties to even */
} float_operation_t;

/* Set up the rounding mode from `math_control` and clear the exception flags. */
void float_operation_begin(word_t math_control);

/*
 * Return `math_control` with the last-exception field updated for any
 * exceptions raised since float_operation_begin() (left alone if none).
 * *trap_needed is set if any raised exception is unmasked.
 */
word_t float_operation_end(word_t math_control, bool *trap_needed);

/* Convert a float to a type at least as wide (float32 -> float64, etc.). */
void float_promote(word_tag_t from_tag, const word_t *from_words, word_tag_t to_tag, word_t *to_words);

/* Convert a float to any float type, rounding as the MCR says when narrowing.
   Converting to the same type copies the value unchanged. */
void float_convert(word_tag_t from_tag, const word_t *from_words, word_tag_t to_tag, word_t *to_words);

/* Convert a signed 32-bit integer to a float type, rounding as the MCR says. */
void float_from_integer(int32_t value, word_tag_t to_tag, word_t *to_words);

/* result = first (op) second; all three have type `tag`. */
void float_arithmetic(float_operation_t operation, word_tag_t tag,
                      const word_t *first, const word_t *second, word_t *result);

/*
 * result = first * second + addend, rounded once (IEEE fusedMultiplyAdd);
 * all four have type `tag`.
 */
void float_multiply_add(word_tag_t tag, const word_t *first, const word_t *second,
                        const word_t *addend, word_t *result);

/*
 * IEEE comparison of two floats of type `tag`. Exactly one of *less, *equal,
 * *greater and *unordered (a NaN operand) is set. +0 and -0 are equal. Only
 * a signalling NaN raises an exception (invalid).
 */
void float_compare(word_tag_t tag, const word_t *first, const word_t *second,
                   bool *less, bool *equal, bool *greater, bool *unordered);

/* Flip the sign bit of a float (also of a NaN); raises no exception. */
void float_negate(word_tag_t tag, word_t *words);

/* Sign and zero tests for the N and Z flags. A NaN is never negative. */
void float_classify(word_tag_t tag, const word_t *words, bool *negative, bool *zero);

bool float_is_nan(word_tag_t tag, const word_t *words);

/*
 * Convert a float to an integer, rounding toward zero whatever the MCR
 * says, and saturating at the limits of int64_t. Returns false for a NaN.
 * SoftFloat's exception flags are left in an undefined state.
 */
bool float_truncate_to_integer(word_tag_t tag, const word_t *words, int64_t *value);

#endif /* FLOATS_H */
