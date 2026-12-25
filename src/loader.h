/*
 * loader.h - Loading program files into physical memory.
 *
 * Both formats hold bytes in code order: the byte at an even byte address is
 * the high byte (first syllable) of the word at half that address. Words
 * are loaded into RAM only, never the I/O page, and are tagged 0 (word).
 *
 * A file is checked completely before anything is loaded: if it has an
 * error or does not fit in memory, the error is printed, memory is left
 * unchanged and the function returns false.
 */
#ifndef LOADER_H
#define LOADER_H

#include "acr200.h"

/* Raw bytes, from the word at `address`. An odd last byte is padded with a zero low byte. */
bool load_binary_file(const char *file_name, physical_address_t address);

/*
 * Motorola S-records (S19, S28 or S37). Their addresses are byte addresses.
 * A word that is only half covered keeps its other byte. The start address
 * in the termination record is only printed.
 */
bool load_s_record_file(const char *file_name);

#endif /* LOADER_H */
