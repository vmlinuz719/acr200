/*
 * characters.c - Character string slices.
 */
#include "characters.h"

#define SLICE_BASE_CHARACTER_SHIFT 9 /* word 1, bit 6 */
#define SLICE_SELECTOR_MASK        0xFFu

void character_slice_to_words(const character_slice_t *slice, word_t *words)
{
    words[0] = low_word_of(slice->base_address);
    words[1] = (word_t)((slice->base_character << SLICE_BASE_CHARACTER_SHIFT)
                        | (high_word_of(slice->base_address) & SLICE_SELECTOR_MASK));
    words[2] = slice->length;
}
