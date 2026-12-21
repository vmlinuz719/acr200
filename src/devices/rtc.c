/*
 * rtc.c - Real-time clock: ticks at a programmable rate using host time.
 *
 * Registers (offset from the device's base address):
 *   0  CONTROL_STATUS  bit 0 RUN, bit 1 INTERRUPT_ENABLE, bit 2 TICK
 *                      TICK is set on every tick; writing 1 to it clears it.
 *   1  RATE            ticks per second, 1 to 10000 (default 60)
 *   2  COUNT_LOW       tick counter, low word; reading it latches COUNT_HIGH
 *   3  COUNT_HIGH      tick counter, high word (as latched)
 * (Bits are numbered from the MSB.)
 */
#include <pthread.h>
#include <stdlib.h>

#include "../interrupt.h"
#include "../util.h"
#include "devices.h"

#define RTC_REGISTER_COUNT 4

enum {
    REGISTER_CONTROL_STATUS = 0,
    REGISTER_RATE           = 1,
    REGISTER_COUNT_LOW      = 2,
    REGISTER_COUNT_HIGH     = 3,
};

#define CONTROL_RUN              WORD_BIT(0)
#define CONTROL_INTERRUPT_ENABLE WORD_BIT(1)
#define STATUS_TICK              WORD_BIT(2)

#define DEFAULT_TICKS_PER_SECOND 60
#define MINIMUM_TICKS_PER_SECOND 1
#define MAXIMUM_TICKS_PER_SECOND 10000

#define NANOSECONDS_PER_SECOND 1000000000L

typedef struct {
    pthread_mutex_t lock;
    bool running;
    bool interrupt_enable;
    bool tick_flag;
    unsigned ticks_per_second;
    uint32_t tick_count;
    word_t latched_count_high;
} rtc_state_t;

static void update_interrupt_request(device_t *device, rtc_state_t *state)
{
    if (state->tick_flag && state->interrupt_enable) {
        interrupt_request(device);
    } else {
        interrupt_cancel(device);
    }
}

static void rtc_reset(device_t *device)
{
    rtc_state_t *state = device->device_state;
    pthread_mutex_lock(&state->lock);
    state->running = false;
    state->interrupt_enable = false;
    state->tick_flag = false;
    state->ticks_per_second = DEFAULT_TICKS_PER_SECOND;
    state->tick_count = 0;
    state->latched_count_high = 0;
    pthread_mutex_unlock(&state->lock);
}

static void add_nanoseconds(struct timespec *time, long nanoseconds)
{
    time->tv_nsec += nanoseconds;
    while (time->tv_nsec >= NANOSECONDS_PER_SECOND) {
        time->tv_nsec -= NANOSECONDS_PER_SECOND;
        time->tv_sec += 1;
    }
}

static void rtc_tick(device_t *device)
{
    rtc_state_t *state = device->device_state;
    pthread_mutex_lock(&state->lock);
    if (state->running) {
        state->tick_count++;
        state->tick_flag = true;
        update_interrupt_request(device, state);
    }
    pthread_mutex_unlock(&state->lock);
}

static unsigned current_rate(rtc_state_t *state)
{
    pthread_mutex_lock(&state->lock);
    unsigned rate = state->ticks_per_second;
    pthread_mutex_unlock(&state->lock);
    return rate;
}

static void rtc_thread_main(device_t *device)
{
    rtc_state_t *state = device->device_state;

    struct timespec next_tick;
    clock_gettime(CLOCK_MONOTONIC, &next_tick);

    while (!device_should_stop(device)) {
        long tick_interval = NANOSECONDS_PER_SECOND / current_rate(state);
        add_nanoseconds(&next_tick, tick_interval);

        /* If the host fell far behind (e.g. the process was suspended), don't try to catch up. */
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > next_tick.tv_sec + 1) {
            next_tick = now;
        }

        if (!device_sleep_until(device, &next_tick)) {
            break;
        }
        rtc_tick(device);
    }
}

static bool rtc_read_register(device_t *device, unsigned register_index, word_t *value)
{
    rtc_state_t *state = device->device_state;
    bool register_exists = true;

    pthread_mutex_lock(&state->lock);
    switch (register_index) {
    case REGISTER_CONTROL_STATUS:
        *value = 0;
        if (state->running) {
            *value |= CONTROL_RUN;
        }
        if (state->interrupt_enable) {
            *value |= CONTROL_INTERRUPT_ENABLE;
        }
        if (state->tick_flag) {
            *value |= STATUS_TICK;
        }
        break;
    case REGISTER_RATE:
        *value = (word_t)state->ticks_per_second;
        break;
    case REGISTER_COUNT_LOW:
        *value = low_word_of(state->tick_count);
        state->latched_count_high = high_word_of(state->tick_count);
        break;
    case REGISTER_COUNT_HIGH:
        *value = state->latched_count_high;
        break;
    default:
        register_exists = false;
        break;
    }
    pthread_mutex_unlock(&state->lock);
    return register_exists;
}

static bool rtc_write_register(device_t *device, unsigned register_index, word_t value)
{
    rtc_state_t *state = device->device_state;
    bool register_exists = true;

    pthread_mutex_lock(&state->lock);
    switch (register_index) {
    case REGISTER_CONTROL_STATUS:
        state->running = (value & CONTROL_RUN) != 0;
        state->interrupt_enable = (value & CONTROL_INTERRUPT_ENABLE) != 0;
        if ((value & STATUS_TICK) != 0) {
            state->tick_flag = false;
        }
        update_interrupt_request(device, state);
        break;
    case REGISTER_RATE:
        if (value >= MINIMUM_TICKS_PER_SECOND && value <= MAXIMUM_TICKS_PER_SECOND) {
            state->ticks_per_second = value;
        }
        break;
    case REGISTER_COUNT_LOW:
        state->tick_count = join_words(value, high_word_of(state->tick_count));
        break;
    case REGISTER_COUNT_HIGH:
        state->tick_count = join_words(low_word_of(state->tick_count), value);
        break;
    default:
        register_exists = false;
        break;
    }
    pthread_mutex_unlock(&state->lock);
    return register_exists;
}

static bool rtc_set_option(device_t *device, const char *option_name, const char *option_value)
{
    rtc_state_t *state = device->device_state;

    if (names_equal(option_name, "rate")) {
        uint32_t rate;
        if (option_value == NULL || !parse_number(option_value, &rate) ||
            rate < MINIMUM_TICKS_PER_SECOND || rate > MAXIMUM_TICKS_PER_SECOND) {
            fprintf(stderr, "rate must be %d to %d ticks per second\n",
                    MINIMUM_TICKS_PER_SECOND, MAXIMUM_TICKS_PER_SECOND);
            return false;
        }
        pthread_mutex_lock(&state->lock);
        state->ticks_per_second = rate;
        pthread_mutex_unlock(&state->lock);
        return true;
    }

    fprintf(stderr, "%s has no option %s\n", device->name, option_name);
    return false;
}

static void rtc_show(device_t *device, FILE *output)
{
    rtc_state_t *state = device->device_state;
    pthread_mutex_lock(&state->lock);
    fprintf(output, "  %s, %u ticks per second, count %u\n",
            state->running ? "running" : "not running",
            state->ticks_per_second, state->tick_count);
    pthread_mutex_unlock(&state->lock);
}

static void rtc_destroy(device_t *device)
{
    rtc_state_t *state = device->device_state;
    pthread_mutex_destroy(&state->lock);
    free(state);
    device->device_state = NULL;
}

static const device_operations_t rtc_operations = {
    .reset = rtc_reset,
    .thread_main = rtc_thread_main,
    .wake_thread = NULL, /* device_sleep_until checks for stop requests */
    .read_register = rtc_read_register,
    .write_register = rtc_write_register,
    .attach = NULL,
    .detach = NULL,
    .set_option = rtc_set_option,
    .show = rtc_show,
    .destroy = rtc_destroy,
};

device_t *rtc_create(const char *name)
{
    rtc_state_t *state = calloc(1, sizeof *state);
    if (state == NULL) {
        return NULL;
    }
    pthread_mutex_init(&state->lock, NULL);
    state->ticks_per_second = DEFAULT_TICKS_PER_SECOND;

    device_t *device = device_allocate(name, "real-time clock", &rtc_operations, state,
                                       RTC_DEFAULT_ADDRESS, RTC_REGISTER_COUNT,
                                       RTC_DEFAULT_LEVEL, RTC_DEFAULT_VECTOR);
    if (device == NULL) {
        pthread_mutex_destroy(&state->lock);
        free(state);
    }
    return device;
}
