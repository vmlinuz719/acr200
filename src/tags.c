/*
 * tags.c - Information about the tag types.
 */
#include "acr200.h"

const char *tag_name(word_tag_t tag)
{
    switch (tag) {
    case TAG_WORD:              return "word";
    case TAG_DOUBLE_WORD:       return "dword";
    case TAG_FLOAT_32:          return "float32";
    case TAG_FLOAT_64:          return "float64";
    case TAG_FLOAT_80:          return "float80";
    case TAG_CHARACTER_SLICE:   return "charslice";
    case TAG_BCD_SLICE:         return "bcdslice";
    case TAG_ACTIVATION_RECORD: return "activation";
    case TAG_INTERRUPT_RECORD:  return "interrupt";
    case TAG_INVALID:           return "invalid";
    }
    return "reserved";
}

unsigned tag_value_size_in_words(word_tag_t tag)
{
    switch (tag) {
    case TAG_WORD:        return 1;
    case TAG_DOUBLE_WORD: return 2;
    case TAG_FLOAT_32:    return 2;
    case TAG_FLOAT_64:    return 4;
    case TAG_FLOAT_80:    return 5;
    case TAG_CHARACTER_SLICE: return 3; /* see characters.h */
    case TAG_BCD_SLICE:   return 2; /* see decimal.h */
    case TAG_ACTIVATION_RECORD: return 3; /* see activation.h */
    case TAG_INTERRUPT_RECORD:  return 6; /* see activation.h */
    default:              return 0; /* reserved or invalid */
    }
}
