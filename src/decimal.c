/*
 * decimal.c - Packed BCD slices and signed decimal arithmetic.
 *
 * Numbers are worked on one digit at a time, as arrays of digits: the exact
 * product of two 31-digit numbers does not fit any C integer type.
 */
#include "decimal.h"

#include <string.h>

#define SLICE_LENGTH_SHIFT     10 /* word 1, bits 1-5 */
#define SLICE_LENGTH_MASK      0x1Fu
#define SLICE_BASE_DIGIT_SHIFT 8  /* word 1, bits 6-7 */
#define SLICE_BASE_DIGIT_MASK  0x3u
#define SLICE_SELECTOR_MASK    0xFFu

#define SIGN_PLUS  0xCu
#define SIGN_MINUS 0xDu

/* ---- Slices ---------------------------------------------------------------- */

bcd_slice_t bcd_slice_from_words(const word_t *words)
{
    bcd_slice_t slice;
    slice.base_address = join_words(words[0], words[1] & SLICE_SELECTOR_MASK);
    slice.base_digit = (words[1] >> SLICE_BASE_DIGIT_SHIFT) & SLICE_BASE_DIGIT_MASK;
    slice.length = (words[1] >> SLICE_LENGTH_SHIFT) & SLICE_LENGTH_MASK;
    return slice;
}

void bcd_slice_to_words(const bcd_slice_t *slice, word_t *words)
{
    words[0] = low_word_of(slice->base_address);
    words[1] = (word_t)((slice->length << SLICE_LENGTH_SHIFT)
                        | (slice->base_digit << SLICE_BASE_DIGIT_SHIFT)
                        | (high_word_of(slice->base_address) & SLICE_SELECTOR_MASK));
}

unsigned bcd_slice_memory_words(const bcd_slice_t *slice)
{
    unsigned nibbles = slice->base_digit + slice->length + 1; /* 1 for the sign */
    return (nibbles + DIGITS_PER_WORD - 1) / DIGITS_PER_WORD;
}

/* How far left nibble `nibble_index`, counted from the base word's first, sits in its word. */
static unsigned nibble_shift(unsigned nibble_index)
{
    return 4 * (DIGITS_PER_WORD - 1 - nibble_index % DIGITS_PER_WORD);
}

/* Move the start of a slice that is not empty past its first digit. */
static void skip_first_digit(bcd_slice_t *slice)
{
    unsigned next_digit = slice->base_digit + 1;
    slice->base_address = (slice->base_address + next_digit / DIGITS_PER_WORD) & VIRTUAL_ADDRESS_MASK;
    slice->base_digit = next_digit % DIGITS_PER_WORD;
    slice->length--;
}

unsigned bcd_slice_take_digit(bcd_slice_t *slice, word_t base_word)
{
    unsigned digit = (base_word >> nibble_shift(slice->base_digit)) & 0xFu;
    skip_first_digit(slice);
    return digit;
}

void bcd_slice_put_digit(bcd_slice_t *slice, unsigned digit, word_t *base_word, word_t *mask)
{
    unsigned shift = nibble_shift(slice->base_digit);
    *base_word = (word_t)(digit << shift);
    *mask = (word_t)(0xFu << shift);
    skip_first_digit(slice);
}

bool decimal_unpack(const bcd_slice_t *slice, const word_t *memory_words, decimal_t *number, unsigned *bad_word)
{
    memset(number, 0, sizeof *number);

    for (unsigned position = 0; position <= slice->length; position++) {
        unsigned nibble_index = slice->base_digit + position;
        unsigned word_index = nibble_index / DIGITS_PER_WORD;
        unsigned nibble = (memory_words[word_index] >> nibble_shift(nibble_index)) & 0xFu;
        bool is_sign = position == slice->length;

        if (is_sign != (nibble > 9)) {
            *bad_word = word_index;
            return false;
        }
        if (is_sign) {
            number->negative = nibble == 0xB || nibble == 0xD;
        } else {
            number->digits[slice->length - 1 - position] = (uint8_t)nibble;
        }
    }
    return true;
}

bool bcd_other_digits_are_zero(const bcd_slice_t *slice, unsigned first_digit, unsigned digit_count,
                               const word_t *memory_words)
{
    for (unsigned position = 0; position < slice->length; position++) {
        if (position >= first_digit && position < first_digit + digit_count) {
            continue;
        }
        unsigned nibble_index = slice->base_digit + position;
        if (((memory_words[nibble_index / DIGITS_PER_WORD] >> nibble_shift(nibble_index)) & 0xFu) != 0) {
            return false;
        }
    }
    return true;
}

void decimal_pack(const bcd_slice_t *slice, const decimal_t *number, word_t *memory_words, word_t *masks)
{
    decimal_pack_part(slice, number, 0, slice->length, memory_words, masks);
}

void decimal_pack_part(const bcd_slice_t *slice, const decimal_t *number, unsigned first_digit,
                       unsigned digit_count, word_t *memory_words, word_t *masks)
{
    unsigned word_count = bcd_slice_memory_words(slice);
    memset(memory_words, 0, word_count * sizeof *memory_words);
    memset(masks, 0, word_count * sizeof *masks);

    for (unsigned position = 0; position <= slice->length; position++) {
        bool is_in_part = position >= first_digit && position < first_digit + digit_count;
        if (!is_in_part && position < slice->length) {
            continue;
        }
        unsigned nibble_index = slice->base_digit + position;
        unsigned word_index = nibble_index / DIGITS_PER_WORD;
        unsigned nibble;
        if (position == slice->length) {
            nibble = number->negative ? SIGN_MINUS : SIGN_PLUS;
        } else {
            nibble = number->digits[slice->length - 1 - position];
        }
        memory_words[word_index] |= (word_t)(nibble << nibble_shift(nibble_index));
        masks[word_index] |= (word_t)(0xFu << nibble_shift(nibble_index));
    }
}

/* ---- Magnitudes ------------------------------------------------------------- */

static int compare_magnitudes(const decimal_t *first, const decimal_t *second)
{
    for (int index = DECIMAL_DIGITS - 1; index >= 0; index--) {
        if (first->digits[index] != second->digits[index]) {
            return first->digits[index] < second->digits[index] ? -1 : 1;
        }
    }
    return 0;
}

/* first += second; the sum must fit. */
static void add_magnitude(decimal_t *first, const decimal_t *second)
{
    unsigned carry = 0;
    for (int index = 0; index < DECIMAL_DIGITS; index++) {
        unsigned sum = first->digits[index] + second->digits[index] + carry;
        carry = sum >= 10;
        first->digits[index] = (uint8_t)(carry ? sum - 10 : sum);
    }
}

/* first -= second; first must be at least second. */
static void subtract_magnitude(decimal_t *first, const decimal_t *second)
{
    int borrow = 0;
    for (int index = 0; index < DECIMAL_DIGITS; index++) {
        int difference = first->digits[index] - second->digits[index] - borrow;
        borrow = difference < 0;
        first->digits[index] = (uint8_t)(borrow ? difference + 10 : difference);
    }
}

/* ---- Signed arithmetic ------------------------------------------------------- */

bool decimal_is_zero(const decimal_t *number)
{
    for (int index = 0; index < DECIMAL_DIGITS; index++) {
        if (number->digits[index] != 0) {
            return false;
        }
    }
    return true;
}

int decimal_compare(const decimal_t *first, const decimal_t *second)
{
    bool first_negative = first->negative && !decimal_is_zero(first);
    bool second_negative = second->negative && !decimal_is_zero(second);
    if (first_negative != second_negative) {
        return first_negative ? -1 : 1;
    }
    int order = compare_magnitudes(first, second);
    return first_negative ? -order : order;
}

decimal_t decimal_add(const decimal_t *first, const decimal_t *second)
{
    decimal_t result = *first;
    if (first->negative == second->negative) {
        add_magnitude(&result, second);
    } else if (compare_magnitudes(first, second) >= 0) {
        subtract_magnitude(&result, second);
    } else {
        result = *second;
        subtract_magnitude(&result, first);
    }
    return result;
}

decimal_t decimal_multiply(const decimal_t *first, const decimal_t *second)
{
    decimal_t result = { { 0 }, first->negative != second->negative };

    /* Both factors come from slices, so only their low 31 digits can be nonzero. */
    for (int first_index = 0; first_index < BCD_SLICE_MAXIMUM_DIGITS; first_index++) {
        unsigned carry = 0;
        for (int second_index = 0; second_index < BCD_SLICE_MAXIMUM_DIGITS; second_index++) {
            uint8_t *digit = &result.digits[first_index + second_index];
            unsigned sum = *digit + first->digits[first_index] * second->digits[second_index] + carry;
            *digit = (uint8_t)(sum % 10);
            carry = sum / 10;
        }
        result.digits[first_index + BCD_SLICE_MAXIMUM_DIGITS] = (uint8_t)carry;
    }
    return result;
}

void decimal_divide(const decimal_t *dividend, const decimal_t *divisor, decimal_t *quotient, decimal_t *remainder)
{
    memset(quotient, 0, sizeof *quotient);
    memset(remainder, 0, sizeof *remainder);
    quotient->negative = dividend->negative != divisor->negative;
    remainder->negative = dividend->negative;

    /* Long division: bring down one digit at a time, then subtract the
       divisor as often as it goes (at most 9 times). */
    for (int index = DECIMAL_DIGITS - 1; index >= 0; index--) {
        memmove(&remainder->digits[1], &remainder->digits[0], DECIMAL_DIGITS - 1);
        remainder->digits[0] = dividend->digits[index];
        while (compare_magnitudes(remainder, divisor) >= 0) {
            subtract_magnitude(remainder, divisor);
            quotient->digits[index]++;
        }
    }
}

bool decimal_truncate(decimal_t *number, unsigned length)
{
    bool lost = false;
    for (unsigned index = length; index < DECIMAL_DIGITS; index++) {
        lost = lost || number->digits[index] != 0;
        number->digits[index] = 0;
    }
    if (decimal_is_zero(number)) {
        number->negative = false;
    }
    return lost;
}

/* ---- Integers ---------------------------------------------------------------- */

decimal_t decimal_from_integer(int32_t integer)
{
    decimal_t result = { { 0 }, integer < 0 };
    uint32_t magnitude = integer < 0 ? 0u - (uint32_t)integer : (uint32_t)integer;
    for (int index = 0; magnitude != 0; index++) {
        result.digits[index] = (uint8_t)(magnitude % 10);
        magnitude /= 10;
    }
    return result;
}

bool decimal_to_integer(const decimal_t *number, int32_t minimum, int32_t maximum, uint32_t *low_bits)
{
    /* Unsigned arithmetic wraps, which is exactly "modulo 2^32". */
    uint32_t magnitude = 0;
    for (int index = DECIMAL_DIGITS - 1; index >= 0; index--) {
        magnitude = magnitude * 10 + number->digits[index];
    }
    *low_bits = number->negative ? 0u - magnitude : magnitude;

    decimal_t lowest = decimal_from_integer(minimum);
    decimal_t highest = decimal_from_integer(maximum);
    return decimal_compare(number, &lowest) >= 0 && decimal_compare(number, &highest) <= 0;
}
