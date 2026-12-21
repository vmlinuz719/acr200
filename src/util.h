/*
 * util.h - Small helpers shared by the console and the devices.
 */
#ifndef UTIL_H
#define UTIL_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Parse an unsigned number. Accepted forms:
 *   1234      decimal
 *   0x1F00    hexadecimal
 *   0o777     octal
 *   0b1010    binary
 * An optional K or M suffix multiplies by 1024 or 1024*1024.
 * Returns false if the text is not a valid number or does not fit in 32 bits.
 */
bool parse_number(const char *text, uint32_t *value);

/* Case-insensitive string equality. */
bool names_equal(const char *first, const char *second);

/* True if `text` is a non-empty prefix of `full_name`, ignoring case. */
bool is_prefix_of(const char *text, const char *full_name);

#endif /* UTIL_H */
