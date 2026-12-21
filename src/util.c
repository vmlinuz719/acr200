/*
 * util.c - Small helpers shared by the console and the devices.
 */
#include "util.h"

#include <ctype.h>
#include <string.h>
#include <strings.h>

static int digit_value(char character)
{
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

bool parse_number(const char *text, uint32_t *value)
{
    unsigned base = 10;
    const char *digits = text;

    if (text[0] == '0' && text[1] != '\0') {
        char prefix = (char)tolower((unsigned char)text[1]);
        if (prefix == 'x') {
            base = 16;
            digits = text + 2;
        } else if (prefix == 'o') {
            base = 8;
            digits = text + 2;
        } else if (prefix == 'b') {
            base = 2;
            digits = text + 2;
        }
    }

    uint64_t result = 0;
    int digit_count = 0;
    const char *position = digits;

    while (*position != '\0') {
        int digit = digit_value(*position);
        if (digit < 0 || (unsigned)digit >= base) {
            break;
        }
        result = result * base + (unsigned)digit;
        if (result > UINT32_MAX) {
            return false;
        }
        digit_count++;
        position++;
    }

    if (digit_count == 0) {
        return false;
    }

    /* Optional size suffix. */
    char suffix = (char)toupper((unsigned char)*position);
    if (suffix == 'K') {
        result *= 1024;
        position++;
    } else if (suffix == 'M') {
        result *= 1024 * 1024;
        position++;
    }

    if (*position != '\0' || result > UINT32_MAX) {
        return false;
    }

    *value = (uint32_t)result;
    return true;
}

bool names_equal(const char *first, const char *second)
{
    return strcasecmp(first, second) == 0;
}

bool is_prefix_of(const char *text, const char *full_name)
{
    size_t text_length = strlen(text);
    if (text_length == 0 || text_length > strlen(full_name)) {
        return false;
    }
    return strncasecmp(text, full_name, text_length) == 0;
}
