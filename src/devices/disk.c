/*
 * disk.c - Simple block disk backed by an image file, using DMA.
 *
 * A block is 256 words (one page). The image file holds each word as two
 * bytes, low byte first; tags are not stored. Words read from disk get the
 * tag TAG_WORD. Reading past the end of the image gives zeros; writing
 * past the end extends it.
 *
 * Registers (offset from the device's base address):
 *   0  CONTROL_STATUS   bit 0 BUSY (read only), bit 1 DONE (read only),
 *                       bit 2 ERROR (read only), bit 3 INTERRUPT_ENABLE,
 *                       bits 14-15 COMMAND (write only: 1 = read, 2 = write)
 *   1  BLOCK_LOW        block number, low word
 *   2  BLOCK_HIGH       block number, high word
 *   3  ADDRESS_LOW      physical memory address, low word
 *   4  ADDRESS_HIGH     physical memory address, high word (low 4 bits used)
 *   5  WORD_COUNT       words to transfer, 1 to 65535
 * (Bits are numbered from the MSB.)
 *
 * Writing a command to CONTROL_STATUS while the disk is not busy starts a
 * transfer. The disk's thread performs it, then sets DONE (and ERROR if it
 * failed) and requests an interrupt if INTERRUPT_ENABLE is set.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../interrupt.h"
#include "../memory.h"
#include "devices.h"

#define DISK_REGISTER_COUNT 6
#define WORDS_PER_BLOCK     256u
#define BYTES_PER_WORD      2u
#define BYTES_PER_BLOCK     (WORDS_PER_BLOCK * BYTES_PER_WORD)

enum {
    REGISTER_CONTROL_STATUS = 0,
    REGISTER_BLOCK_LOW      = 1,
    REGISTER_BLOCK_HIGH     = 2,
    REGISTER_ADDRESS_LOW    = 3,
    REGISTER_ADDRESS_HIGH   = 4,
    REGISTER_WORD_COUNT     = 5,
};

#define STATUS_BUSY             WORD_BIT(0)
#define STATUS_DONE             WORD_BIT(1)
#define STATUS_ERROR            WORD_BIT(2)
#define CONTROL_INTERRUPT_ENABLE WORD_BIT(3)
#define CONTROL_COMMAND_MASK    (WORD_BIT(14) | WORD_BIT(15))

typedef enum {
    COMMAND_NONE  = 0,
    COMMAND_READ  = 1,
    COMMAND_WRITE = 2,
} disk_command_t;

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t command_ready;

    /* Attached image */
    int image_file;   /* -1 when nothing is attached */
    char *image_name;

    /* Registers */
    bool busy;
    bool done;
    bool error;
    bool interrupt_enable;
    uint32_t block_number;
    physical_address_t memory_address;
    word_t word_count;

    /* Command waiting for the thread, or COMMAND_NONE */
    disk_command_t pending_command;
} disk_state_t;

/* A transfer, copied out of the registers so the thread can run it without the lock. */
typedef struct {
    disk_command_t command;
    uint32_t block_number;
    physical_address_t memory_address;
    uint32_t word_count;
    int image_file;
} disk_transfer_t;

static void update_interrupt_request(device_t *device, disk_state_t *state)
{
    if (state->done && state->interrupt_enable) {
        interrupt_request(device);
    } else {
        interrupt_cancel(device);
    }
}

static void disk_reset(device_t *device)
{
    disk_state_t *state = device->device_state;
    pthread_mutex_lock(&state->lock);
    state->busy = false;
    state->done = false;
    state->error = false;
    state->interrupt_enable = false;
    state->block_number = 0;
    state->memory_address = 0;
    state->word_count = 0;
    state->pending_command = COMMAND_NONE;
    pthread_mutex_unlock(&state->lock);
}

/* ---- Transfers ----------------------------------------------------------- */

static void bytes_to_words(const unsigned char *bytes, word_t *words, uint32_t word_count)
{
    for (uint32_t index = 0; index < word_count; index++) {
        word_t low_byte = bytes[index * 2];
        word_t high_byte = bytes[index * 2 + 1];
        words[index] = (word_t)(low_byte | (high_byte << 8));
    }
}

static void words_to_bytes(const word_t *words, unsigned char *bytes, uint32_t word_count)
{
    for (uint32_t index = 0; index < word_count; index++) {
        bytes[index * 2] = (unsigned char)(words[index] & 0xFF);
        bytes[index * 2 + 1] = (unsigned char)(words[index] >> 8);
    }
}

static bool perform_read(const disk_transfer_t *transfer, word_t *words, unsigned char *bytes)
{
    size_t byte_count = (size_t)transfer->word_count * BYTES_PER_WORD;
    off_t file_offset = (off_t)transfer->block_number * BYTES_PER_BLOCK;

    /* Anything past the end of the image reads as zero. */
    memset(bytes, 0, byte_count);
    size_t bytes_done = 0;
    while (bytes_done < byte_count) {
        ssize_t result = pread(transfer->image_file, bytes + bytes_done,
                               byte_count - bytes_done, file_offset + (off_t)bytes_done);
        if (result < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (result == 0) {
            break; /* end of file */
        }
        bytes_done += (size_t)result;
    }

    bytes_to_words(bytes, words, transfer->word_count);
    return dma_write(transfer->memory_address, words, transfer->word_count, TAG_WORD) == MEMORY_OK;
}

static bool perform_write(const disk_transfer_t *transfer, word_t *words, unsigned char *bytes)
{
    if (dma_read(transfer->memory_address, words, transfer->word_count) != MEMORY_OK) {
        return false;
    }
    words_to_bytes(words, bytes, transfer->word_count);

    size_t byte_count = (size_t)transfer->word_count * BYTES_PER_WORD;
    off_t file_offset = (off_t)transfer->block_number * BYTES_PER_BLOCK;
    size_t bytes_done = 0;
    while (bytes_done < byte_count) {
        ssize_t result = pwrite(transfer->image_file, bytes + bytes_done,
                                byte_count - bytes_done, file_offset + (off_t)bytes_done);
        if (result < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        bytes_done += (size_t)result;
    }
    return true;
}

static bool perform_transfer(const disk_transfer_t *transfer)
{
    if (transfer->image_file < 0 || transfer->word_count == 0) {
        return false;
    }

    word_t *words = malloc(transfer->word_count * sizeof *words);
    unsigned char *bytes = malloc(transfer->word_count * BYTES_PER_WORD);
    bool succeeded = false;

    if (words != NULL && bytes != NULL) {
        if (transfer->command == COMMAND_READ) {
            succeeded = perform_read(transfer, words, bytes);
        } else if (transfer->command == COMMAND_WRITE) {
            succeeded = perform_write(transfer, words, bytes);
        }
    }

    free(words);
    free(bytes);
    return succeeded;
}

/* ---- Thread ------------------------------------------------------------------ */

/* Waits for a command. Returns false if the device was asked to stop instead. */
static bool wait_for_command(device_t *device, disk_state_t *state, disk_transfer_t *transfer)
{
    pthread_mutex_lock(&state->lock);
    while (state->pending_command == COMMAND_NONE && !device_should_stop(device)) {
        pthread_cond_wait(&state->command_ready, &state->lock);
    }
    if (device_should_stop(device)) {
        pthread_mutex_unlock(&state->lock);
        return false;
    }

    transfer->command = state->pending_command;
    transfer->block_number = state->block_number;
    transfer->memory_address = state->memory_address;
    transfer->word_count = state->word_count;
    transfer->image_file = state->image_file;
    state->pending_command = COMMAND_NONE;
    pthread_mutex_unlock(&state->lock);
    return true;
}

static void finish_command(device_t *device, disk_state_t *state, bool succeeded)
{
    pthread_mutex_lock(&state->lock);
    state->busy = false;
    state->done = true;
    state->error = !succeeded;
    update_interrupt_request(device, state);
    pthread_mutex_unlock(&state->lock);
}

static void disk_thread_main(device_t *device)
{
    disk_state_t *state = device->device_state;
    disk_transfer_t transfer;

    while (wait_for_command(device, state, &transfer)) {
        bool succeeded = perform_transfer(&transfer);
        finish_command(device, state, succeeded);
    }
}

static void disk_wake_thread(device_t *device)
{
    disk_state_t *state = device->device_state;
    pthread_mutex_lock(&state->lock);
    pthread_cond_broadcast(&state->command_ready);
    pthread_mutex_unlock(&state->lock);
}

/* ---- Registers ---------------------------------------------------------------- */

static bool disk_read_register(device_t *device, unsigned register_index, word_t *value)
{
    disk_state_t *state = device->device_state;
    bool register_exists = true;

    pthread_mutex_lock(&state->lock);
    switch (register_index) {
    case REGISTER_CONTROL_STATUS:
        *value = 0;
        if (state->busy) {
            *value |= STATUS_BUSY;
        }
        if (state->done) {
            *value |= STATUS_DONE;
        }
        if (state->error) {
            *value |= STATUS_ERROR;
        }
        if (state->interrupt_enable) {
            *value |= CONTROL_INTERRUPT_ENABLE;
        }
        break;
    case REGISTER_BLOCK_LOW:
        *value = low_word_of(state->block_number);
        break;
    case REGISTER_BLOCK_HIGH:
        *value = high_word_of(state->block_number);
        break;
    case REGISTER_ADDRESS_LOW:
        *value = low_word_of(state->memory_address);
        break;
    case REGISTER_ADDRESS_HIGH:
        *value = high_word_of(state->memory_address);
        break;
    case REGISTER_WORD_COUNT:
        *value = state->word_count;
        break;
    default:
        register_exists = false;
        break;
    }
    pthread_mutex_unlock(&state->lock);
    return register_exists;
}

/* Caller holds state->lock. */
static void start_command(disk_state_t *state, disk_command_t command)
{
    state->busy = true;
    state->done = false;
    state->error = false;
    state->pending_command = command;
    pthread_cond_signal(&state->command_ready);
}

static bool disk_write_register(device_t *device, unsigned register_index, word_t value)
{
    disk_state_t *state = device->device_state;
    bool register_exists = true;

    pthread_mutex_lock(&state->lock);
    switch (register_index) {
    case REGISTER_CONTROL_STATUS: {
        state->interrupt_enable = (value & CONTROL_INTERRUPT_ENABLE) != 0;
        disk_command_t command = (disk_command_t)(value & CONTROL_COMMAND_MASK);
        if (!state->busy && (command == COMMAND_READ || command == COMMAND_WRITE)) {
            start_command(state, command);
        }
        update_interrupt_request(device, state);
        break;
    }
    case REGISTER_BLOCK_LOW:
        state->block_number = join_words(value, high_word_of(state->block_number));
        break;
    case REGISTER_BLOCK_HIGH:
        state->block_number = join_words(low_word_of(state->block_number), value);
        break;
    case REGISTER_ADDRESS_LOW:
        state->memory_address = join_words(value, high_word_of(state->memory_address)) & PHYSICAL_ADDRESS_MASK;
        break;
    case REGISTER_ADDRESS_HIGH:
        state->memory_address = join_words(low_word_of(state->memory_address), value) & PHYSICAL_ADDRESS_MASK;
        break;
    case REGISTER_WORD_COUNT:
        state->word_count = value;
        break;
    default:
        register_exists = false;
        break;
    }
    pthread_mutex_unlock(&state->lock);
    return register_exists;
}

/* ---- Attach, show, destroy ---------------------------------------------------- */

static void disk_detach(device_t *device)
{
    disk_state_t *state = device->device_state;
    if (state->image_file >= 0) {
        close(state->image_file);
        state->image_file = -1;
    }
    free(state->image_name);
    state->image_name = NULL;
}

static bool disk_attach(device_t *device, const char *file_name)
{
    disk_state_t *state = device->device_state;

    int image_file = open(file_name, O_RDWR | O_CREAT, 0644);
    if (image_file < 0) {
        fprintf(stderr, "Cannot open %s: %s\n", file_name, strerror(errno));
        return false;
    }

    disk_detach(device);
    state->image_file = image_file;
    state->image_name = strdup(file_name);
    return true;
}

static void disk_show(device_t *device, FILE *output)
{
    disk_state_t *state = device->device_state;

    if (state->image_file < 0) {
        fprintf(output, "  not attached\n");
        return;
    }

    struct stat image_status;
    long long block_count = 0;
    if (fstat(state->image_file, &image_status) == 0) {
        block_count = (long long)((image_status.st_size + BYTES_PER_BLOCK - 1) / BYTES_PER_BLOCK);
    }
    fprintf(output, "  attached to %s (%lld blocks)\n", state->image_name, block_count);
}

static void disk_destroy(device_t *device)
{
    disk_state_t *state = device->device_state;
    disk_detach(device);
    pthread_cond_destroy(&state->command_ready);
    pthread_mutex_destroy(&state->lock);
    free(state);
    device->device_state = NULL;
}

static const device_operations_t disk_operations = {
    .reset = disk_reset,
    .thread_main = disk_thread_main,
    .wake_thread = disk_wake_thread,
    .read_register = disk_read_register,
    .write_register = disk_write_register,
    .attach = disk_attach,
    .detach = disk_detach,
    .set_option = NULL,
    .show = disk_show,
    .destroy = disk_destroy,
};

device_t *disk_create(const char *name)
{
    disk_state_t *state = calloc(1, sizeof *state);
    if (state == NULL) {
        return NULL;
    }
    pthread_mutex_init(&state->lock, NULL);
    pthread_cond_init(&state->command_ready, NULL);
    state->image_file = -1;

    device_t *device = device_allocate(name, "block disk", &disk_operations, state,
                                       DISK_DEFAULT_ADDRESS, DISK_REGISTER_COUNT,
                                       DISK_DEFAULT_LEVEL, DISK_DEFAULT_VECTOR);
    if (device == NULL) {
        pthread_cond_destroy(&state->command_ready);
        pthread_mutex_destroy(&state->lock);
        free(state);
    }
    return device;
}
