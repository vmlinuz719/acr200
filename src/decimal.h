/*
 * decimal.h - Packed BCD slices and signed decimal arithmetic.
 *
 * A BCD slice (tag TAG_BCD_SLICE, 2 words) is a pointer to a signed packed
 * decimal number in memory:
 *   word 0  base address, low 16 bits
 *   word 1  bit 0      reserved
 *           bits 1-5   length in digits, 0-31, not counting the sign
 *           bits 6-7   base digit: which nibble of the base word is first
 *           bits 8-15  base address, selector
 * Nibble 0 of a word is bits 0-3 (the most significant). The number is its
 * digits, most significant first, then one sign nibble: A, C, E and F are
 * plus, B and D minus. Results are written with C or D.
 *
 * The functions here only compute; isa.c reads and writes the memory.
 */
#ifndef DECIMAL_H
#define DECIMAL_H

#include "acr200.h"

#define BCD_SLICE_WORDS          2
#define BCD_SLICE_MAXIMUM_DIGITS 31
#define DIGITS_PER_WORD          4

/* The most words a number can touch: 3 skipped nibbles, 31 digits and a sign. */
#define BCD_MAXIMUM_MEMORY_WORDS 9

typedef struct {
    virtual_address_t base_address;
    unsigned base_digit; /* 0-3 */
    unsigned length;     /* 0-31, not counting the sign */
} bcd_slice_t;

bcd_slice_t bcd_slice_from_words(const word_t *words);
void bcd_slice_to_words(const bcd_slice_t *slice, word_t *words);

/* Number of memory words the slice's digits and sign touch. */
unsigned bcd_slice_memory_words(const bcd_slice_t *slice);

/* Make a slice start `count` digits later, at most its length, with the same end. */
void bcd_slice_skip_digits(bcd_slice_t *slice, unsigned count);

/* Remove the first digit from a slice that is not empty: returns the digit, from
   the slice's base word, which is not checked. The sign stays with the rest. */
unsigned bcd_slice_take_digit(bcd_slice_t *slice, word_t base_word);

/* Remove the first digit from a slice that is not empty, to write `digit` there: gets
   the bits to replace in the slice's base word, as decimal_pack() does. */
void bcd_slice_put_digit(bcd_slice_t *slice, unsigned digit, word_t *base_word, word_t *mask);

/* Room for the exact product of two 31-digit numbers. */
#define DECIMAL_DIGITS (2 * BCD_SLICE_MAXIMUM_DIGITS)

typedef struct {
    uint8_t digits[DECIMAL_DIGITS]; /* least significant first */
    bool negative;                  /* may be set for a zero read from memory */
} decimal_t;

/*
 * Read a slice's number from the memory words it touches. Returns false if a
 * digit is not 0-9 or the sign is not A-F; *bad_word is then the index of
 * the word holding that nibble.
 */
bool decimal_unpack(const bcd_slice_t *slice, const word_t *memory_words, decimal_t *number, unsigned *bad_word);

/*
 * Lay out a number's low digits and sign as memory words. `masks` gets a 1
 * for every bit that belongs to the slice; the others must be left alone.
 */
void decimal_pack(const bcd_slice_t *slice, const decimal_t *number, word_t *memory_words, word_t *masks);

/* The same, but `masks` leaves out every digit except the `digit_count` that
   start at `first_digit`, 0 being the most significant (the sign is always in it). */
void decimal_pack_part(const bcd_slice_t *slice, const decimal_t *number, unsigned first_digit,
                       unsigned digit_count, word_t *memory_words, word_t *masks);

/* Whether every digit except those is 0 in memory. Digits and sign need not be valid. */
bool bcd_other_digits_are_zero(const bcd_slice_t *slice, unsigned first_digit, unsigned digit_count,
                               const word_t *memory_words);

bool decimal_is_zero(const decimal_t *number);

/* Negative, zero or positive as first < second, equal or greater (+0 = -0). */
int decimal_compare(const decimal_t *first, const decimal_t *second);

decimal_t decimal_add(const decimal_t *first, const decimal_t *second);
decimal_t decimal_multiply(const decimal_t *first, const decimal_t *second);

/* Truncates toward zero; the remainder has the dividend's sign. The divisor
   must not be zero. */
void decimal_divide(const decimal_t *dividend, const decimal_t *divisor, decimal_t *quotient, decimal_t *remainder);

/* Keep only the low `length` digits, and make a zero positive. Returns true
   if a nonzero digit was lost. */
bool decimal_truncate(decimal_t *number, unsigned length);

decimal_t decimal_from_integer(int32_t integer);

/* The number modulo 2^32 in *low_bits. Returns whether it lies in minimum..maximum. */
bool decimal_to_integer(const decimal_t *number, int32_t minimum, int32_t maximum, uint32_t *low_bits);

#endif /* DECIMAL_H */
