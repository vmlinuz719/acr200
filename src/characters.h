/*
 * characters.h - Character string slices.
 *
 * A character slice (tag TAG_CHARACTER_SLICE, 3 words) is a pointer to a
 * string of 8-bit characters in memory:
 *   word 0  base address, low 16 bits
 *   word 1  bits 0-5   reserved
 *           bit 6      base character: which byte of the base word is first
 *           bit 7      reserved
 *           bits 8-15  base address, selector
 *   word 2  length in characters, 0-65535
 * Byte 0 of a word is bits 0-7 (the most significant).
 */
#ifndef CHARACTERS_H
#define CHARACTERS_H

#include "acr200.h"

#define CHARACTER_SLICE_WORDS          3
#define CHARACTER_SLICE_MAXIMUM_LENGTH 0xFFFFu

typedef struct {
    virtual_address_t base_address;
    unsigned base_character; /* 0-1 */
    word_t length;
} character_slice_t;

character_slice_t character_slice_from_words(const word_t *words); /* ignores the reserved bits */

/* The reserved bits are written as 0. */
void character_slice_to_words(const character_slice_t *slice, word_t *words);

#endif
