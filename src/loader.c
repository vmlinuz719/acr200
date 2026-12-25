/*
 * loader.c - Loading program files into physical memory.
 */
#include "loader.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "memory.h"

/* The largest byte count is FF, so a record has at most 2 + 2 + 2 * 255 characters. */
#define MAXIMUM_RECORD_CHARACTERS 514
#define RECORD_LINE_SIZE          1024
#define MAXIMUM_RECORD_BYTES      255
#define TRANSFER_WORDS            256

/* ---- Raw binary ----------------------------------------------------------------- */

/* Read up to TRANSFER_WORDS words, high byte first. Returns how many were read. */
static uint32_t read_binary_words(FILE *file, word_t *words)
{
    uint8_t bytes[2 * TRANSFER_WORDS];
    size_t byte_count = fread(bytes, 1, sizeof bytes, file);
    if (byte_count % 2 != 0) {
        bytes[byte_count] = 0; /* the buffer's size is even, so there is room */
        byte_count++;
    }
    for (size_t index = 0; index < byte_count / 2; index++) {
        words[index] = (word_t)((bytes[2 * index] << 8) | bytes[2 * index + 1]);
    }
    return (uint32_t)(byte_count / 2);
}

/* Go through the file once, checking that it fits or, if `store` is set, loading it. */
static bool process_binary_file(FILE *file, const char *file_name, physical_address_t address,
                                bool store, uint32_t *words_loaded)
{
    word_t words[TRANSFER_WORDS];
    uint32_t word_count;
    *words_loaded = 0;
    while ((word_count = read_binary_words(file, words)) != 0) {
        if (address + *words_loaded + word_count > memory_get_size()) {
            fprintf(stderr, "%s: does not fit in memory at %05X\n", file_name, address);
            return false;
        }
        if (store) {
            dma_write(address + *words_loaded, words, word_count, TAG_WORD);
        }
        *words_loaded += word_count;
    }
    if (ferror(file)) {
        perror(file_name);
        return false;
    }
    return true;
}

bool load_binary_file(const char *file_name, physical_address_t address)
{
    FILE *file = fopen(file_name, "rb");
    if (file == NULL) {
        perror(file_name);
        return false;
    }

    uint32_t words_loaded = 0;
    bool succeeded = process_binary_file(file, file_name, address, false, &words_loaded);
    if (succeeded) {
        rewind(file);
        succeeded = process_binary_file(file, file_name, address, true, &words_loaded);
    }
    fclose(file);

    if (succeeded) {
        printf("Loaded %u words at %05X\n", words_loaded, address);
    }
    return succeeded;
}

/* ---- Motorola S-records --------------------------------------------------------- */

typedef struct {
    int type;         /* 0-9 */
    uint32_t address; /* a byte address; for S5 and S6 a record count */
    uint8_t data[MAXIMUM_RECORD_BYTES];
    uint32_t data_length;
} s_record_t;

typedef struct {
    uint32_t data_records;
    uint32_t bytes;
    bool has_start_address;
    uint32_t start_address; /* a byte address */
} s_record_summary_t;

static int hex_digit_value(char digit)
{
    if (digit >= '0' && digit <= '9') {
        return digit - '0';
    }
    if (digit >= 'A' && digit <= 'F') {
        return digit - 'A' + 10;
    }
    if (digit >= 'a' && digit <= 'f') {
        return digit - 'a' + 10;
    }
    return -1;
}

/* Parse one record, without its line end. Returns NULL, or what is wrong with it. */
static const char *parse_s_record(const char *line, s_record_t *record)
{
    /* Address bytes for each record type; 0 marks the reserved type S4. */
    static const uint32_t address_lengths[10] = { 2, 2, 3, 4, 0, 2, 3, 4, 3, 2 };

    if ((line[0] != 'S' && line[0] != 's') || line[1] < '0' || line[1] > '9') {
        return "not an S-record";
    }
    record->type = line[1] - '0';
    uint32_t address_length = address_lengths[record->type];
    if (address_length == 0) {
        return "unsupported record type";
    }

    const char *digits = line + 2;
    size_t digit_count = strlen(digits);
    if (digit_count % 2 != 0 || digit_count < 2 || digit_count > MAXIMUM_RECORD_CHARACTERS - 2) {
        return "wrong record length";
    }
    uint8_t bytes[1 + MAXIMUM_RECORD_BYTES]; /* the byte count, then that many bytes */
    uint32_t byte_count = (uint32_t)(digit_count / 2);
    uint32_t sum = 0;
    for (uint32_t index = 0; index < byte_count; index++) {
        int high_digit = hex_digit_value(digits[2 * index]);
        int low_digit = hex_digit_value(digits[2 * index + 1]);
        if (high_digit < 0 || low_digit < 0) {
            return "invalid hexadecimal digit";
        }
        bytes[index] = (uint8_t)(high_digit * 16 + low_digit);
        sum += bytes[index];
    }
    if (bytes[0] != byte_count - 1 || bytes[0] < address_length + 1) {
        return "wrong record length";
    }
    if ((sum & 0xFFu) != 0xFFu) { /* the checksum is the complement of the other bytes' sum */
        return "wrong checksum";
    }

    record->address = 0;
    for (uint32_t index = 0; index < address_length; index++) {
        record->address = (record->address << 8) | bytes[1 + index];
    }
    record->data_length = byte_count - 1 - address_length - 1;
    memcpy(record->data, bytes + 1 + address_length, record->data_length);
    return NULL;
}

static bool is_data_record(const s_record_t *record)
{
    return record->type >= 1 && record->type <= 3;
}

/* Store the record's bytes, keeping the other half of partly covered words. */
static void store_s_record(const s_record_t *record)
{
    for (uint32_t index = 0; index < record->data_length; index++) {
        uint32_t byte_address = record->address + index;
        word_t value;
        dma_read(byte_address / 2, &value, 1);
        if (byte_address % 2 == 0) {
            value = (word_t)((value & 0x00FFu) | (record->data[index] << 8));
        } else {
            value = (word_t)((value & 0xFF00u) | record->data[index]);
        }
        dma_write(byte_address / 2, &value, 1, TAG_WORD);
    }
}

/* Check a record against memory and the records before it. Returns NULL, or what is wrong. */
static const char *check_s_record(const s_record_t *record, const s_record_summary_t *summary)
{
    if (summary->has_start_address) {
        return "record after the termination record";
    }
    if (is_data_record(record) &&
        (uint64_t)record->address + record->data_length > 2 * (uint64_t)memory_get_size()) {
        return "data does not fit in memory";
    }
    if ((record->type == 5 || record->type == 6) && record->address != summary->data_records) {
        return "wrong record count";
    }
    return NULL;
}

/* Go through the file once, checking it or, if `store` is set, loading it. */
static bool process_s_record_file(FILE *file, const char *file_name, bool store,
                                  s_record_summary_t *summary)
{
    *summary = (s_record_summary_t){ 0 };
    char line[RECORD_LINE_SIZE];
    int line_number = 0;
    while (fgets(line, sizeof line, file) != NULL) {
        line_number++;
        size_t length = strlen(line);
        while (length > 0 && isspace((unsigned char)line[length - 1])) {
            length--;
        }
        line[length] = '\0';
        if (length == 0) {
            continue;
        }

        s_record_t record;
        const char *problem = parse_s_record(line, &record);
        if (problem == NULL) {
            problem = check_s_record(&record, summary);
        }
        if (problem != NULL) {
            fprintf(stderr, "%s line %d: %s\n", file_name, line_number, problem);
            return false;
        }

        if (is_data_record(&record)) {
            if (store) {
                store_s_record(&record);
            }
            summary->data_records++;
            summary->bytes += record.data_length;
        } else if (record.type >= 7) {
            summary->has_start_address = true;
            summary->start_address = record.address;
        }
    }
    if (ferror(file)) {
        perror(file_name);
        return false;
    }
    if (summary->data_records == 0 && !summary->has_start_address) {
        fprintf(stderr, "%s: no S-records found\n", file_name);
        return false;
    }
    return true;
}

bool load_s_record_file(const char *file_name)
{
    FILE *file = fopen(file_name, "r");
    if (file == NULL) {
        perror(file_name);
        return false;
    }

    s_record_summary_t summary;
    bool succeeded = process_s_record_file(file, file_name, false, &summary);
    if (succeeded) {
        rewind(file);
        succeeded = process_s_record_file(file, file_name, true, &summary);
    }
    fclose(file);
    if (!succeeded) {
        return false;
    }

    printf("Loaded %u bytes from %u data records\n", summary.bytes, summary.data_records);
    if (summary.has_start_address) {
        uint32_t word_address = summary.start_address / 2;
        printf("Start address %02X:%04X.%u\n", word_address >> 16, word_address & 0xFFFFu,
               summary.start_address % 2);
    }
    return true;
}
