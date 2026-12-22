/*
 * floats.c - Conversion between floating-point values in memory and
 * Berkeley SoftFloat's types.
 */
#include "floats.h"

#include "cpu.h"
#include "float80_multiply_add.h"

/* Join `word_count` words, least significant first, into one number. */
static uint64_t join_word_sequence(const word_t *words, unsigned word_count)
{
    uint64_t result = 0;
    for (unsigned index = word_count; index > 0; index--) {
        result = (result << 16) | words[index - 1];
    }
    return result;
}

/* Split a number into `word_count` words, least significant first. */
static void split_into_words(uint64_t value, word_t *words, unsigned word_count)
{
    for (unsigned index = 0; index < word_count; index++) {
        words[index] = (word_t)(value & 0xFFFFu);
        value >>= 16;
    }
}

float32_t float32_from_words(const word_t *words)
{
    float32_t value;
    value.v = (uint32_t)join_word_sequence(words, FLOAT32_WORDS);
    return value;
}

void float32_to_words(float32_t value, word_t *words)
{
    split_into_words(value.v, words, FLOAT32_WORDS);
}

float64_t float64_from_words(const word_t *words)
{
    float64_t value;
    value.v = join_word_sequence(words, FLOAT64_WORDS);
    return value;
}

void float64_to_words(float64_t value, word_t *words)
{
    split_into_words(value.v, words, FLOAT64_WORDS);
}

/* Significand in words 0-3, then sign and exponent in word 4 (x87 layout). */
extFloat80_t float80_from_words(const word_t *words)
{
    extFloat80_t value;
    value.signif = join_word_sequence(words, 4);
    value.signExp = words[4];
    return value;
}

void float80_to_words(extFloat80_t value, word_t *words)
{
    split_into_words(value.signif, words, 4);
    words[4] = value.signExp;
}

/* ---- Arithmetic --------------------------------------------------------- */

static uint_fast8_t softfloat_rounding_mode_for(word_t math_control)
{
    unsigned rounding_mode = (math_control & MCR_ROUNDING_MODE_MASK) >> MCR_ROUNDING_MODE_SHIFT;
    switch (rounding_mode) {
    case MCR_ROUND_DOWN:        return softfloat_round_min;
    case MCR_ROUND_UP:          return softfloat_round_max;
    case MCR_ROUND_TOWARD_ZERO: return softfloat_round_minMag;
    default:                    return softfloat_round_near_even;
    }
}

void float_operation_begin(word_t math_control)
{
    /* These SoftFloat settings are thread-local (see the Makefile), so each CPU has its own. */
    softfloat_roundingMode = softfloat_rounding_mode_for(math_control);
    softfloat_detectTininess = softfloat_tininess_afterRounding;
    extF80_roundingPrecision = 80;
    softfloat_exceptionFlags = 0;
}

/* One IEEE exception: SoftFloat's flag, the MCR code and the MCR mask bit. */
typedef struct {
    uint_fast8_t softfloat_flag;
    unsigned exception_code;
    word_t mask_bit;
} exception_mapping_t;

/* In priority order: the first one raised is the one recorded. */
static const exception_mapping_t exception_mappings[] = {
    { softfloat_flag_invalid,   MCR_EXCEPTION_INVALID,        MCR_MASK_INVALID },
    { softfloat_flag_infinite,  MCR_EXCEPTION_DIVIDE_BY_ZERO, MCR_MASK_DIVIDE_BY_ZERO },
    { softfloat_flag_overflow,  MCR_EXCEPTION_OVERFLOW,       MCR_MASK_OVERFLOW },
    { softfloat_flag_underflow, MCR_EXCEPTION_UNDERFLOW,      MCR_MASK_UNDERFLOW },
    { softfloat_flag_inexact,   MCR_EXCEPTION_INEXACT,        MCR_MASK_INEXACT },
};
#define EXCEPTION_MAPPING_COUNT (sizeof exception_mappings / sizeof exception_mappings[0])

word_t float_operation_end(word_t math_control, bool *trap_needed)
{
    *trap_needed = false;
    bool recorded = false;

    for (size_t index = 0; index < EXCEPTION_MAPPING_COUNT; index++) {
        const exception_mapping_t *mapping = &exception_mappings[index];
        if ((softfloat_exceptionFlags & mapping->softfloat_flag) == 0) {
            continue;
        }
        if (!recorded) {
            math_control &= (word_t)~MCR_LAST_EXCEPTION_MASK;
            math_control |= (word_t)(mapping->exception_code << MCR_LAST_EXCEPTION_SHIFT);
            recorded = true;
        }
        if ((math_control & mapping->mask_bit) == 0) {
            *trap_needed = true;
        }
    }
    return math_control;
}

void float_promote(word_tag_t from_tag, const word_t *from_words, word_tag_t to_tag, word_t *to_words)
{
    if (from_tag == to_tag) {
        unsigned word_count = tag_value_size_in_words(to_tag);
        for (unsigned index = 0; index < word_count; index++) {
            to_words[index] = from_words[index];
        }
        return;
    }

    if (from_tag == TAG_FLOAT_32 && to_tag == TAG_FLOAT_64) {
        float64_to_words(f32_to_f64(float32_from_words(from_words)), to_words);
    } else if (from_tag == TAG_FLOAT_32 && to_tag == TAG_FLOAT_80) {
        float80_to_words(f32_to_extF80(float32_from_words(from_words)), to_words);
    } else if (from_tag == TAG_FLOAT_64 && to_tag == TAG_FLOAT_80) {
        float80_to_words(f64_to_extF80(float64_from_words(from_words)), to_words);
    }
}

void float_convert(word_tag_t from_tag, const word_t *from_words, word_tag_t to_tag, word_t *to_words)
{
    /* Widening, and the same type, are handled by promotion. */
    unsigned from_size = tag_value_size_in_words(from_tag);
    unsigned to_size = tag_value_size_in_words(to_tag);
    if (from_size <= to_size) {
        float_promote(from_tag, from_words, to_tag, to_words);
        return;
    }

    /* Narrowing. */
    if (from_tag == TAG_FLOAT_64 && to_tag == TAG_FLOAT_32) {
        float32_to_words(f64_to_f32(float64_from_words(from_words)), to_words);
    } else if (from_tag == TAG_FLOAT_80 && to_tag == TAG_FLOAT_32) {
        float32_to_words(extF80_to_f32(float80_from_words(from_words)), to_words);
    } else if (from_tag == TAG_FLOAT_80 && to_tag == TAG_FLOAT_64) {
        float64_to_words(extF80_to_f64(float80_from_words(from_words)), to_words);
    }
}

void float_from_integer(int32_t value, word_tag_t to_tag, word_t *to_words)
{
    if (to_tag == TAG_FLOAT_32) {
        float32_to_words(i32_to_f32(value), to_words);
    } else if (to_tag == TAG_FLOAT_64) {
        float64_to_words(i32_to_f64(value), to_words);
    } else if (to_tag == TAG_FLOAT_80) {
        float80_to_words(i32_to_extF80(value), to_words);
    }
}

void float_arithmetic(float_operation_t operation, word_tag_t tag,
                      const word_t *first, const word_t *second, word_t *result)
{
    if (tag == TAG_FLOAT_32) {
        float32_t a = float32_from_words(first);
        float32_t b = float32_from_words(second);
        float32_t answer;
        switch (operation) {
        case FLOAT_MULTIPLY:  answer = f32_mul(a, b); break;
        case FLOAT_DIVIDE:    answer = f32_div(a, b); break;
        case FLOAT_REMAINDER: answer = f32_rem(a, b); break;
        default:              answer = f32_add(a, b); break;
        }
        float32_to_words(answer, result);
    } else if (tag == TAG_FLOAT_64) {
        float64_t a = float64_from_words(first);
        float64_t b = float64_from_words(second);
        float64_t answer;
        switch (operation) {
        case FLOAT_MULTIPLY:  answer = f64_mul(a, b); break;
        case FLOAT_DIVIDE:    answer = f64_div(a, b); break;
        case FLOAT_REMAINDER: answer = f64_rem(a, b); break;
        default:              answer = f64_add(a, b); break;
        }
        float64_to_words(answer, result);
    } else if (tag == TAG_FLOAT_80) {
        extFloat80_t a = float80_from_words(first);
        extFloat80_t b = float80_from_words(second);
        extFloat80_t answer;
        switch (operation) {
        case FLOAT_MULTIPLY:  answer = extF80_mul(a, b); break;
        case FLOAT_DIVIDE:    answer = extF80_div(a, b); break;
        case FLOAT_REMAINDER: answer = extF80_rem(a, b); break;
        default:              answer = extF80_add(a, b); break;
        }
        float80_to_words(answer, result);
    }
}

void float_multiply_add(word_tag_t tag, const word_t *first, const word_t *second,
                        const word_t *addend, word_t *result)
{
    if (tag == TAG_FLOAT_32) {
        float32_t answer = f32_mulAdd(float32_from_words(first), float32_from_words(second),
                                      float32_from_words(addend));
        float32_to_words(answer, result);
    } else if (tag == TAG_FLOAT_64) {
        float64_t answer = f64_mulAdd(float64_from_words(first), float64_from_words(second),
                                      float64_from_words(addend));
        float64_to_words(answer, result);
    } else if (tag == TAG_FLOAT_80) {
        extFloat80_t answer = float80_multiply_add(float80_from_words(first), float80_from_words(second),
                                                   float80_from_words(addend));
        float80_to_words(answer, result);
    }
}

void float_compare(word_tag_t tag, const word_t *first, const word_t *second,
                   bool *less, bool *equal, bool *greater, bool *unordered)
{
    /* The _quiet comparisons and eq raise invalid only for signalling NaNs. */
    *less = false;
    *equal = false;
    *greater = false;

    if (tag == TAG_FLOAT_32) {
        float32_t a = float32_from_words(first);
        float32_t b = float32_from_words(second);
        *equal = f32_eq(a, b);
        *less = f32_lt_quiet(a, b);
        *greater = f32_lt_quiet(b, a);
    } else if (tag == TAG_FLOAT_64) {
        float64_t a = float64_from_words(first);
        float64_t b = float64_from_words(second);
        *equal = f64_eq(a, b);
        *less = f64_lt_quiet(a, b);
        *greater = f64_lt_quiet(b, a);
    } else if (tag == TAG_FLOAT_80) {
        extFloat80_t a = float80_from_words(first);
        extFloat80_t b = float80_from_words(second);
        *equal = extF80_eq(a, b);
        *less = extF80_lt_quiet(a, b);
        *greater = extF80_lt_quiet(b, a);
    }

    *unordered = !*equal && !*less && !*greater;
}

void float_negate(word_tag_t tag, word_t *words)
{
    /* The sign is the top bit of the value's last (most significant) word. */
    unsigned last_word = tag_value_size_in_words(tag) - 1;
    words[last_word] ^= 0x8000u;
}

/* Sign, NaN and zero tests on a float's bits. */
static void classify_bits(word_tag_t tag, const word_t *words, bool *sign_out, bool *nan_out, bool *zero_out)
{
    bool sign = false;
    bool is_nan = false;
    bool is_zero = false;

    if (tag == TAG_FLOAT_32) {
        uint32_t bits = float32_from_words(words).v;
        uint32_t exponent = (bits >> 23) & 0xFFu;
        uint32_t fraction = bits & 0x7FFFFFu;
        sign = (bits >> 31) != 0;
        is_nan = exponent == 0xFFu && fraction != 0;
        is_zero = exponent == 0 && fraction == 0;
    } else if (tag == TAG_FLOAT_64) {
        uint64_t bits = float64_from_words(words).v;
        uint64_t exponent = (bits >> 52) & 0x7FFu;
        uint64_t fraction = bits & UINT64_C(0xFFFFFFFFFFFFF);
        sign = (bits >> 63) != 0;
        is_nan = exponent == 0x7FFu && fraction != 0;
        is_zero = exponent == 0 && fraction == 0;
    } else if (tag == TAG_FLOAT_80) {
        extFloat80_t value = float80_from_words(words);
        unsigned exponent = value.signExp & 0x7FFFu;
        uint64_t fraction = value.signif & UINT64_C(0x7FFFFFFFFFFFFFFF); /* without the explicit integer bit */
        sign = (value.signExp & 0x8000u) != 0;
        is_nan = exponent == 0x7FFFu && fraction != 0;
        is_zero = exponent == 0 && value.signif == 0;
    }

    *sign_out = sign;
    *nan_out = is_nan;
    *zero_out = is_zero;
}

void float_classify(word_tag_t tag, const word_t *words, bool *negative, bool *zero)
{
    bool sign;
    bool is_nan;
    classify_bits(tag, words, &sign, &is_nan, zero);
    *negative = sign && !is_nan;
}

bool float_is_nan(word_tag_t tag, const word_t *words)
{
    bool sign;
    bool is_nan;
    bool is_zero;
    classify_bits(tag, words, &sign, &is_nan, &is_zero);
    return is_nan;
}

bool float_truncate_to_integer(word_tag_t tag, const word_t *words, int64_t *value)
{
    bool sign;
    bool is_nan;
    bool is_zero;
    classify_bits(tag, words, &sign, &is_nan, &is_zero);
    if (is_nan) {
        return false;
    }

    softfloat_exceptionFlags = 0;
    int64_t result = 0;
    if (tag == TAG_FLOAT_32) {
        result = f32_to_i64(float32_from_words(words), softfloat_round_minMag, false);
    } else if (tag == TAG_FLOAT_64) {
        result = f64_to_i64(float64_from_words(words), softfloat_round_minMag, false);
    } else if (tag == TAG_FLOAT_80) {
        result = extF80_to_i64(float80_from_words(words), softfloat_round_minMag, false);
    }

    /* Out of range: SoftFloat's x86-style result does not say which way, so
       saturate by the float's sign. */
    if ((softfloat_exceptionFlags & softfloat_flag_invalid) != 0) {
        result = sign ? INT64_MIN : INT64_MAX;
    }
    *value = result;
    return true;
}
