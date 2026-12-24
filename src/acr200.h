/*
 * acr200.h - Basic types and architectural constants shared by the
 * whole emulator.
 */
#ifndef ACR200_H
#define ACR200_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Bit numbering
 * -------------
 * The architecture numbers bits from the most significant end: bit 0 of a
 * 16-bit word is the MSB and bit 15 is the LSB. WORD_BIT() turns an
 * architectural bit number into a mask, so the code can name bits the same
 * way the architecture documents do.
 */
#define WORD_BIT(bit_number) ((uint16_t)(0x8000u >> (bit_number)))

typedef uint16_t word_t;
typedef uint32_t physical_address_t; /* 20 significant bits */
typedef uint32_t virtual_address_t;  /* 24 significant bits */

/* ---- Memory geometry ---------------------------------------------------- */

#define WORDS_PER_PAGE    256u
#define PAGE_OFFSET_MASK  0xFFu
#define PAGE_NUMBER_SHIFT 8

#define PHYSICAL_ADDRESS_SPACE_WORDS (1u << 20)
#define PHYSICAL_ADDRESS_MASK        (PHYSICAL_ADDRESS_SPACE_WORDS - 1)
#define VIRTUAL_ADDRESS_SPACE_WORDS  (1u << 24)
#define VIRTUAL_ADDRESS_MASK         (VIRTUAL_ADDRESS_SPACE_WORDS - 1)

/*
 * The top 4K words of the physical address space hold device registers
 * (memory-mapped I/O). RAM can fill everything below it.
 */
#define IO_PAGE_BASE         0xFF000u
#define IO_PAGE_SIZE_WORDS   0x1000u
#define MAXIMUM_MEMORY_WORDS IO_PAGE_BASE

/* ---- Tags ----------------------------------------------------------------
 *
 * Every word in memory carries a 4-bit tag giving the type of the value
 * that starts there. A multi-word value (stored least significant word
 * first) carries its type tag on the first word and TAG_INVALID on every
 * following word.
 *
 * Tags only matter when values are pushed to or popped from the stack.
 * The memory system, the MMU, devices and DMA never check them. A store
 * always overwrites the tags of the words it writes with the stored value's
 * type (see cpu_store_value). Words that
 * come from outside the CPU (DMA, the console's load, and its deposit
 * unless given a tag) are tagged TAG_WORD.
 *
 * Floats are IEEE 754 (binary32, binary64 and 80-bit extended), computed
 * with Berkeley SoftFloat (third_party/berkeley-softfloat-3). BCD slices are
 * described in decimal.h, activation and interrupt records in activation.h.
 * The format of the character slice is not defined yet.
 */
typedef enum {
    TAG_WORD              = 0x0, /* 16-bit word or near pointer */
    TAG_DOUBLE_WORD       = 0x1, /* 32-bit double word or 24-bit far pointer (top 8 bits ignored) */
    TAG_FLOAT_32          = 0x2, /* IEEE 754 binary32 */
    TAG_FLOAT_64          = 0x3, /* IEEE 754 binary64 */
    TAG_FLOAT_80          = 0x4, /* IEEE 754 80-bit extended */
    TAG_CHARACTER_SLICE   = 0x5, /* 8-bit character string slice */
    TAG_BCD_SLICE         = 0x6, /* pointer to a signed packed BCD number */
    TAG_ACTIVATION_RECORD = 0x7, /* procedure call activation record */
    TAG_INTERRUPT_RECORD  = 0x8, /* activation record of a trap, interrupt or privileged call */
    /* 0x9 to 0xE are reserved */
    TAG_INVALID           = 0xF, /* invalid; also marks the later words of a multi-word value */
} word_tag_t;

#define TAG_MASK 0xFu

/* Short name of a tag, e.g. "word" or "float32"; "reserved" for 9 to 14. */
const char *tag_name(word_tag_t tag);

/*
 * Number of words a value of this type occupies, or 0 if that is not known
 * yet (character slices) or the tag is reserved or invalid.
 */
unsigned tag_value_size_in_words(word_tag_t tag);

typedef struct {
    word_t  value;
    uint8_t tag;
} tagged_word_t;

static inline tagged_word_t make_tagged_word(word_t value, word_tag_t tag)
{
    tagged_word_t word;
    word.value = value;
    word.tag = (uint8_t)(tag & TAG_MASK);
    return word;
}

/* The tag stored on word number `word_index` of a multi-word value. */
static inline word_tag_t tag_for_word_of_value(word_tag_t type_tag, unsigned word_index)
{
    if (word_index == 0) {
        return type_tag;
    }
    return TAG_INVALID;
}

/* Multi-word values are little-endian: least significant word first. */
static inline uint32_t join_words(word_t low_word, word_t high_word)
{
    return ((uint32_t)high_word << 16) | low_word;
}

static inline word_t low_word_of(uint32_t value)
{
    return (word_t)(value & 0xFFFFu);
}

static inline word_t high_word_of(uint32_t value)
{
    return (word_t)(value >> 16);
}

/* ---- Processors and interrupts ------------------------------------------ */

#define MAXIMUM_CPUS          16
#define INTERRUPT_LEVEL_COUNT 16 /* levels 0 (lowest) to 15 (highest) */

#endif /* ACR200_H */
