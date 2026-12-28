/*
 * tty.c - Console terminal, connected to the emulator's stdin and stdout.
 *
 * Registers (offset from the device's base address):
 *   0  RECEIVE_STATUS    bit 0 READY (read only), bit 1 INTERRUPT_ENABLE
 *   1  RECEIVE_DATA      the character received; reading it clears READY
 *   2  TRANSMIT_STATUS   bit 0 READY (read only), bit 1 INTERRUPT_ENABLE
 *   3  TRANSMIT_DATA     writing sends the low 8 bits to the terminal
 * (Bits are numbered from the MSB.)
 *
 * Writing TRANSMIT_DATA clears READY until the character has been sent; one
 * written while READY is clear is lost. An enabled transmit interrupt is
 * requested whenever READY becomes set, and when it is enabled with READY set.
 *
 * Input and output each have a thread while the machine runs. The device's
 * own thread reads the input; it also starts and joins the output thread,
 * which sends a character still waiting when the machine stops. While there is no
 * output thread ("step"), characters are sent at once and READY stays set.
 *
 * Receive and transmit share one interrupt level and vector; the handler
 * reads both status registers to see which side needs attention.
 *
 * Typing Ctrl-E stops the machine and returns to the command prompt.
 * Input is read only when stdin is a terminal, so command scripts piped
 * into the emulator are not swallowed by the guest.
 */
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../console.h"
#include "../interrupt.h"
#include "../machine.h"
#include "devices.h"

#define TTY_REGISTER_COUNT 4

enum {
    REGISTER_RECEIVE_STATUS  = 0,
    REGISTER_RECEIVE_DATA    = 1,
    REGISTER_TRANSMIT_STATUS = 2,
    REGISTER_TRANSMIT_DATA   = 3,
};

#define STATUS_READY            WORD_BIT(0)
#define STATUS_INTERRUPT_ENABLE WORD_BIT(1)

#define STOP_CHARACTER          0x05 /* Ctrl-E */
#define INPUT_POLL_MILLISECONDS 20

typedef struct {
    pthread_mutex_t lock;
    word_t received_character;
    bool receive_ready;
    bool receive_interrupt_enable;
    unsigned long received_dropped; /* received while the previous one was unread */

    pthread_cond_t transmit_wake; /* a character to send, or a stop request */
    unsigned char transmit_character; /* valid while !transmit_ready */
    bool transmit_ready;
    bool transmit_interrupt_enable;
    bool transmitter_running;
    unsigned long transmitted_dropped; /* written while the previous one was being sent */
} tty_state_t;

/* Caller holds state->lock. Request or cancel the interrupt to match the device state. */
static void update_interrupt_request(device_t *device, tty_state_t *state)
{
    bool receive_wants_interrupt = state->receive_ready && state->receive_interrupt_enable;
    bool transmit_wants_interrupt = state->transmit_ready && state->transmit_interrupt_enable;

    if (receive_wants_interrupt || transmit_wants_interrupt) {
        interrupt_request(device);
    } else {
        interrupt_cancel(device);
    }
}

static void tty_reset(device_t *device)
{
    tty_state_t *state = device->device_state;
    pthread_mutex_lock(&state->lock);
    state->received_character = 0;
    state->receive_ready = false;
    state->receive_interrupt_enable = false;
    state->received_dropped = 0;
    state->transmit_ready = true;
    state->transmit_interrupt_enable = false;
    state->transmitted_dropped = 0;
    pthread_mutex_unlock(&state->lock);
}

static void tty_receive_character(device_t *device, unsigned char character)
{
    tty_state_t *state = device->device_state;
    pthread_mutex_lock(&state->lock);
    if (state->receive_ready) {
        state->received_dropped++;
    } else {
        state->received_character = character;
        state->receive_ready = true;
        update_interrupt_request(device, state);
    }
    pthread_mutex_unlock(&state->lock);
}

static void send_character(unsigned char character)
{
    putchar(character);
    fflush(stdout);
}

/*
 * The output thread. It does not hold the lock while it writes, so a CPU
 * is never held up by a slow terminal. It sends a waiting character before
 * it looks for a stop request: the CPUs have stopped by then.
 */
static void *transmitter_main(void *argument)
{
    device_t *device = argument;
    tty_state_t *state = device->device_state;

    pthread_mutex_lock(&state->lock);
    state->transmitter_running = true;
    while (true) {
        if (!state->transmit_ready) {
            unsigned char character = state->transmit_character;
            pthread_mutex_unlock(&state->lock);
            send_character(character);
            pthread_mutex_lock(&state->lock);
            state->transmit_ready = true;
            update_interrupt_request(device, state);
        } else if (device_should_stop(device)) {
            break;
        } else {
            pthread_cond_wait(&state->transmit_wake, &state->lock);
        }
    }
    state->transmitter_running = false;
    pthread_mutex_unlock(&state->lock);
    return NULL;
}

/* Caller holds state->lock. */
static void tty_transmit_character(device_t *device, tty_state_t *state, unsigned char character)
{
    if (!state->transmit_ready) {
        state->transmitted_dropped++;
        return;
    }
    if (state->transmitter_running) {
        state->transmit_character = character;
        state->transmit_ready = false;
        pthread_cond_signal(&state->transmit_wake);
    } else {
        send_character(character);
    }
    update_interrupt_request(device, state);
}

static void receive_until_stopped(device_t *device)
{
    struct pollfd input;
    input.fd = STDIN_FILENO;
    input.events = POLLIN;

    while (!device_should_stop(device)) {
        int ready_count = poll(&input, 1, INPUT_POLL_MILLISECONDS);
        if (ready_count <= 0) {
            continue;
        }

        unsigned char character;
        ssize_t bytes_read = read(STDIN_FILENO, &character, 1);
        if (bytes_read != 1) {
            continue;
        }

        if (character == STOP_CHARACTER) {
            machine_request_stop("Stopped by Ctrl-E");
            continue;
        }
        tty_receive_character(device, character);
    }
}

static void tty_thread_main(device_t *device)
{
    pthread_t transmitter;
    int error = pthread_create(&transmitter, NULL, transmitter_main, device);
    if (error != 0) {
        /* Characters are then sent by the CPUs, as for "step". */
        fprintf(stderr, "Cannot start the output thread for %s: %s\n", device->name, strerror(error));
    }
    if (console_is_interactive()) {
        receive_until_stopped(device);
    }
    if (error == 0) {
        pthread_join(transmitter, NULL);
    }
}

/* Wakes the output thread; the input thread polls with a timeout. */
static void tty_wake_thread(device_t *device)
{
    tty_state_t *state = device->device_state;
    pthread_mutex_lock(&state->lock);
    pthread_cond_signal(&state->transmit_wake);
    pthread_mutex_unlock(&state->lock);
}

static bool tty_read_register(device_t *device, unsigned register_index, word_t *value)
{
    tty_state_t *state = device->device_state;
    bool register_exists = true;

    pthread_mutex_lock(&state->lock);
    switch (register_index) {
    case REGISTER_RECEIVE_STATUS:
        *value = 0;
        if (state->receive_ready) {
            *value |= STATUS_READY;
        }
        if (state->receive_interrupt_enable) {
            *value |= STATUS_INTERRUPT_ENABLE;
        }
        break;
    case REGISTER_RECEIVE_DATA:
        *value = state->received_character;
        state->receive_ready = false;
        update_interrupt_request(device, state);
        break;
    case REGISTER_TRANSMIT_STATUS:
        *value = 0;
        if (state->transmit_ready) {
            *value |= STATUS_READY;
        }
        if (state->transmit_interrupt_enable) {
            *value |= STATUS_INTERRUPT_ENABLE;
        }
        break;
    case REGISTER_TRANSMIT_DATA:
        *value = 0;
        break;
    default:
        register_exists = false;
        break;
    }
    pthread_mutex_unlock(&state->lock);
    return register_exists;
}

static bool tty_write_register(device_t *device, unsigned register_index, word_t value)
{
    tty_state_t *state = device->device_state;
    bool register_exists = true;

    pthread_mutex_lock(&state->lock);
    switch (register_index) {
    case REGISTER_RECEIVE_STATUS:
        state->receive_interrupt_enable = (value & STATUS_INTERRUPT_ENABLE) != 0;
        update_interrupt_request(device, state);
        break;
    case REGISTER_RECEIVE_DATA:
        break; /* read only */
    case REGISTER_TRANSMIT_STATUS:
        state->transmit_interrupt_enable = (value & STATUS_INTERRUPT_ENABLE) != 0;
        update_interrupt_request(device, state);
        break;
    case REGISTER_TRANSMIT_DATA:
        tty_transmit_character(device, state, (unsigned char)(value & 0xFF));
        break;
    default:
        register_exists = false;
        break;
    }
    pthread_mutex_unlock(&state->lock);
    return register_exists;
}

static void tty_show(device_t *device, FILE *output)
{
    tty_state_t *state = device->device_state;
    pthread_mutex_lock(&state->lock);
    fprintf(output, "  input %s, receive ready %s, characters dropped %lu\n",
            console_is_interactive() ? "from terminal" : "disabled (stdin is not a terminal)",
            state->receive_ready ? "yes" : "no", state->received_dropped);
    fprintf(output, "  output: transmit ready %s, characters dropped %lu\n",
            state->transmit_ready ? "yes" : "no", state->transmitted_dropped);
    pthread_mutex_unlock(&state->lock);
}

static void tty_destroy(device_t *device)
{
    tty_state_t *state = device->device_state;
    pthread_cond_destroy(&state->transmit_wake);
    pthread_mutex_destroy(&state->lock);
    free(state);
    device->device_state = NULL;
}

static const device_operations_t tty_operations = {
    .reset = tty_reset,
    .thread_main = tty_thread_main,
    .wake_thread = tty_wake_thread,
    .read_register = tty_read_register,
    .write_register = tty_write_register,
    .attach = NULL,
    .detach = NULL,
    .set_option = NULL,
    .show = tty_show,
    .destroy = tty_destroy,
};

device_t *tty_create(const char *name)
{
    tty_state_t *state = calloc(1, sizeof *state);
    if (state == NULL) {
        return NULL;
    }
    pthread_mutex_init(&state->lock, NULL);
    pthread_cond_init(&state->transmit_wake, NULL);
    state->transmit_ready = true;

    device_t *device = device_allocate(name, "console terminal", &tty_operations, state,
                                       TTY_DEFAULT_ADDRESS, TTY_REGISTER_COUNT,
                                       TTY_DEFAULT_LEVEL, TTY_DEFAULT_VECTOR);
    if (device == NULL) {
        pthread_cond_destroy(&state->transmit_wake);
        pthread_mutex_destroy(&state->lock);
        free(state);
    }
    return device;
}
