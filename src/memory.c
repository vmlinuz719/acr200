/*
 * memory.c - Physical memory, the I/O page and DMA.
 */
#include "memory.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "device.h"

/*
 * One cell per word of RAM. Layout of a cell:
 *   bits 0-15 (host numbering): the word's value
 *   bits 16-19:                 the word's tag
 */
static _Atomic uint32_t *memory_cells = NULL;
static uint32_t installed_memory_words = MAXIMUM_MEMORY_WORDS;

static uint32_t pack_cell(tagged_word_t word)
{
    uint32_t tag_bits = (uint32_t)(word.tag & TAG_MASK) << 16;
    return tag_bits | word.value;
}

static tagged_word_t unpack_cell(uint32_t cell)
{
    tagged_word_t word;
    word.value = (word_t)(cell & 0xFFFFu);
    word.tag = (uint8_t)((cell >> 16) & TAG_MASK);
    return word;
}

static bool is_io_page_address(physical_address_t address)
{
    return address >= IO_PAGE_BASE && address < PHYSICAL_ADDRESS_SPACE_WORDS;
}

static bool is_installed_ram_address(physical_address_t address)
{
    return address < installed_memory_words;
}

bool memory_initialize(void)
{
    memory_cells = malloc(MAXIMUM_MEMORY_WORDS * sizeof *memory_cells);
    if (memory_cells == NULL) {
        return false;
    }
    for (uint32_t address = 0; address < MAXIMUM_MEMORY_WORDS; address++) {
        atomic_init(&memory_cells[address], 0);
    }
    return true;
}

void memory_shutdown(void)
{
    free((void *)memory_cells);
    memory_cells = NULL;
}

bool memory_set_size(uint32_t size_in_words)
{
    if (size_in_words == 0 || size_in_words > MAXIMUM_MEMORY_WORDS) {
        return false;
    }
    if (size_in_words % WORDS_PER_PAGE != 0) {
        return false;
    }

    /* Memory that becomes visible again starts out cleared. */
    for (uint32_t address = installed_memory_words; address < size_in_words; address++) {
        atomic_store_explicit(&memory_cells[address], 0, memory_order_relaxed);
    }
    installed_memory_words = size_in_words;
    return true;
}

uint32_t memory_get_size(void)
{
    return installed_memory_words;
}

void memory_clear(void)
{
    for (uint32_t address = 0; address < MAXIMUM_MEMORY_WORDS; address++) {
        atomic_store_explicit(&memory_cells[address], 0, memory_order_relaxed);
    }
}

memory_status_t physical_read(physical_address_t address, tagged_word_t *result)
{
    if (is_io_page_address(address)) {
        word_t register_value;
        if (!device_read_register(address, &register_value)) {
            return MEMORY_NO_DEVICE;
        }
        *result = make_tagged_word(register_value, TAG_WORD);
        return MEMORY_OK;
    }

    if (!is_installed_ram_address(address)) {
        return MEMORY_NONEXISTENT;
    }

    uint32_t cell = atomic_load_explicit(&memory_cells[address], memory_order_relaxed);
    *result = unpack_cell(cell);
    return MEMORY_OK;
}

memory_status_t physical_check(physical_address_t address)
{
    if (is_io_page_address(address)) {
        if (!device_has_register(address)) {
            return MEMORY_NO_DEVICE;
        }
        return MEMORY_OK;
    }
    if (!is_installed_ram_address(address)) {
        return MEMORY_NONEXISTENT;
    }
    return MEMORY_OK;
}

memory_status_t physical_write(physical_address_t address, tagged_word_t value)
{
    if (is_io_page_address(address)) {
        /* Device registers hold plain values; the tag is dropped. */
        if (!device_write_register(address, value.value)) {
            return MEMORY_NO_DEVICE;
        }
        return MEMORY_OK;
    }

    if (!is_installed_ram_address(address)) {
        return MEMORY_NONEXISTENT;
    }

    atomic_store_explicit(&memory_cells[address], pack_cell(value), memory_order_relaxed);
    return MEMORY_OK;
}

memory_status_t physical_compare_and_swap(physical_address_t address,
                                          tagged_word_t expected,
                                          tagged_word_t desired,
                                          tagged_word_t *previous_value,
                                          bool *swapped)
{
    if (is_io_page_address(address)) {
        return MEMORY_IO_NOT_ALLOWED;
    }
    if (!is_installed_ram_address(address)) {
        return MEMORY_NONEXISTENT;
    }

    /* On failure, atomic_compare_exchange stores the current cell in expected_cell. */
    uint32_t expected_cell = pack_cell(expected);
    bool did_swap = atomic_compare_exchange_strong_explicit(&memory_cells[address],
                                                            &expected_cell,
                                                            pack_cell(desired),
                                                            memory_order_seq_cst,
                                                            memory_order_seq_cst);
    if (did_swap) {
        *previous_value = expected;
    } else {
        *previous_value = unpack_cell(expected_cell);
    }
    *swapped = did_swap;
    return MEMORY_OK;
}

void memory_fence(void)
{
    atomic_thread_fence(memory_order_seq_cst);
}

/* Checks that a DMA transfer stays inside installed RAM. */
static memory_status_t check_dma_range(physical_address_t address, uint32_t word_count)
{
    uint64_t end_address = (uint64_t)address + word_count;

    if (end_address > installed_memory_words) {
        if (end_address > IO_PAGE_BASE) {
            return MEMORY_IO_NOT_ALLOWED;
        }
        return MEMORY_NONEXISTENT;
    }
    return MEMORY_OK;
}

memory_status_t dma_read(physical_address_t address, word_t *buffer, uint32_t word_count)
{
    memory_status_t status = check_dma_range(address, word_count);
    if (status != MEMORY_OK) {
        return status;
    }

    for (uint32_t index = 0; index < word_count; index++) {
        uint32_t cell = atomic_load_explicit(&memory_cells[address + index], memory_order_relaxed);
        buffer[index] = unpack_cell(cell).value;
    }
    /* Make the transfer an ordering point, as a real bus transaction would be. */
    memory_fence();
    return MEMORY_OK;
}

memory_status_t dma_write(physical_address_t address, const word_t *buffer,
                          uint32_t word_count, word_tag_t tag)
{
    memory_status_t status = check_dma_range(address, word_count);
    if (status != MEMORY_OK) {
        return status;
    }

    for (uint32_t index = 0; index < word_count; index++) {
        tagged_word_t word = make_tagged_word(buffer[index], tag);
        atomic_store_explicit(&memory_cells[address + index], pack_cell(word), memory_order_relaxed);
    }
    memory_fence();
    return MEMORY_OK;
}

const char *memory_status_name(memory_status_t status)
{
    switch (status) {
    case MEMORY_OK:             return "ok";
    case MEMORY_NONEXISTENT:    return "nonexistent memory";
    case MEMORY_NO_DEVICE:      return "no device register at address";
    case MEMORY_IO_NOT_ALLOWED: return "operation not allowed on the I/O page";
    }
    return "unknown memory status";
}
