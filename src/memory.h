/*
 * memory.h - Physical memory, the I/O page and DMA.
 *
 * Every word of RAM is stored together with its tag in one 32-bit atomic
 * cell, so a word and its tag are always read and written together, even
 * when several CPU and device threads touch the same address.
 *
 * Ordinary reads and writes use relaxed ordering. Programs that share data
 * between CPUs must use memory_fence() or physical_compare_and_swap(), which
 * are sequentially consistent.
 */
#ifndef MEMORY_H
#define MEMORY_H

#include "ultramini.h"

typedef enum {
    MEMORY_OK,
    MEMORY_NONEXISTENT,    /* address above installed RAM */
    MEMORY_NO_DEVICE,      /* I/O page address with no device register */
    MEMORY_IO_NOT_ALLOWED, /* operation not allowed on the I/O page */
} memory_status_t;

bool memory_initialize(void);
void memory_shutdown(void);

/* Installed RAM size in words: a multiple of the page size, at most MAXIMUM_MEMORY_WORDS. */
bool memory_set_size(uint32_t size_in_words);
uint32_t memory_get_size(void);
void memory_clear(void);

/* Accesses from a CPU. Addresses in the I/O page go to device registers. */
memory_status_t physical_read(physical_address_t address, tagged_word_t *result);
memory_status_t physical_write(physical_address_t address, tagged_word_t value);

/* Check, without accessing it, that a read or write at `address` would succeed. */
memory_status_t physical_check(physical_address_t address);

/*
 * Atomically: if the word at `address` (value and tag) equals `expected`,
 * replace it with `desired`. `previous_value` receives the word that was
 * there before. Not allowed on the I/O page.
 */
memory_status_t physical_compare_and_swap(physical_address_t address,
                                          tagged_word_t expected,
                                          tagged_word_t desired,
                                          tagged_word_t *previous_value,
                                          bool *swapped);

void memory_fence(void);

/*
 * Accesses from a device (DMA). These go to RAM only, never to the I/O page.
 * dma_write gives every word written the tag `tag`.
 */
memory_status_t dma_read(physical_address_t address, word_t *buffer, uint32_t word_count);
memory_status_t dma_write(physical_address_t address, const word_t *buffer,
                          uint32_t word_count, word_tag_t tag);

const char *memory_status_name(memory_status_t status);

#endif /* MEMORY_H */
