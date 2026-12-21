/*
 * device.c - The device registry, the I/O page map and device threads.
 */
#include "device.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "interrupt.h"
#include "util.h"

#define MAXIMUM_DEVICES 32

/* Longest a device thread sleeps before checking for a stop request. */
#define STOP_CHECK_INTERVAL_NANOSECONDS (20 * 1000 * 1000)

static device_t *registered_devices[MAXIMUM_DEVICES];
static int registered_device_count = 0;

/* For each word of the I/O page, the device whose register is there (or NULL).
   Rebuilt only while the machine is stopped, so CPU threads can read it freely. */
static device_t *io_page_map[IO_PAGE_SIZE_WORDS];

/* ---- Allocation and registry --------------------------------------------- */

device_t *device_allocate(const char *name, const char *description,
                          const device_operations_t *operations, void *device_state,
                          physical_address_t register_base, unsigned register_count,
                          int interrupt_level, word_t interrupt_vector)
{
    device_t *device = calloc(1, sizeof *device);
    if (device == NULL) {
        return NULL;
    }

    snprintf(device->name, sizeof device->name, "%s", name);
    device->description = description;
    device->operations = operations;
    device->device_state = device_state;
    device->enabled = true;
    device->register_base = register_base;
    device->register_count = register_count;
    device->interrupt_level = interrupt_level;
    device->interrupt_vector = interrupt_vector;
    device->interrupt_requested = false;
    device->thread_started = false;
    atomic_init(&device->stop_requested, false);
    return device;
}

bool device_register(device_t *device)
{
    if (registered_device_count >= MAXIMUM_DEVICES) {
        fprintf(stderr, "Too many devices; cannot register %s\n", device->name);
        return false;
    }
    if (device_find(device->name) != NULL) {
        fprintf(stderr, "A device named %s already exists\n", device->name);
        return false;
    }
    registered_devices[registered_device_count] = device;
    registered_device_count++;
    return true;
}

device_t *device_find(const char *name)
{
    for (int index = 0; index < registered_device_count; index++) {
        if (names_equal(registered_devices[index]->name, name)) {
            return registered_devices[index];
        }
    }
    return NULL;
}

int device_count(void)
{
    return registered_device_count;
}

device_t *device_get(int index)
{
    if (index < 0 || index >= registered_device_count) {
        return NULL;
    }
    return registered_devices[index];
}

void device_destroy_all(void)
{
    for (int index = 0; index < registered_device_count; index++) {
        device_t *device = registered_devices[index];
        if (device->operations->detach != NULL) {
            device->operations->detach(device);
        }
        if (device->operations->destroy != NULL) {
            device->operations->destroy(device);
        }
        free(device);
        registered_devices[index] = NULL;
    }
    registered_device_count = 0;
}

/* ---- I/O page map -------------------------------------------------------- */

bool device_rebuild_io_map(void)
{
    memset(io_page_map, 0, sizeof io_page_map);

    for (int index = 0; index < registered_device_count; index++) {
        device_t *device = registered_devices[index];
        if (!device->enabled) {
            continue;
        }

        for (unsigned offset = 0; offset < device->register_count; offset++) {
            unsigned map_index = device->register_base + offset - IO_PAGE_BASE;
            device_t *existing_device = io_page_map[map_index];
            if (existing_device != NULL) {
                fprintf(stderr, "Register address %05X is used by both %s and %s\n",
                        device->register_base + offset, existing_device->name, device->name);
                return false;
            }
            io_page_map[map_index] = device;
        }
    }
    return true;
}

static device_t *device_at_address(physical_address_t address)
{
    if (address < IO_PAGE_BASE || address >= IO_PAGE_BASE + IO_PAGE_SIZE_WORDS) {
        return NULL;
    }
    return io_page_map[address - IO_PAGE_BASE];
}

bool device_read_register(physical_address_t address, word_t *value)
{
    device_t *device = device_at_address(address);
    if (device == NULL || device->operations->read_register == NULL) {
        return false;
    }
    unsigned register_index = address - device->register_base;
    return device->operations->read_register(device, register_index, value);
}

bool device_write_register(physical_address_t address, word_t value)
{
    device_t *device = device_at_address(address);
    if (device == NULL || device->operations->write_register == NULL) {
        return false;
    }
    unsigned register_index = address - device->register_base;
    return device->operations->write_register(device, register_index, value);
}

bool device_has_register(physical_address_t address)
{
    return device_at_address(address) != NULL;
}

/* ---- Machine-wide control ------------------------------------------------- */

void device_reset_all(void)
{
    for (int index = 0; index < registered_device_count; index++) {
        device_t *device = registered_devices[index];
        interrupt_cancel(device);
        if (device->operations->reset != NULL) {
            device->operations->reset(device);
        }
    }
}

static void *device_thread_entry(void *argument)
{
    device_t *device = argument;
    device->operations->thread_main(device);
    return NULL;
}

void device_start_all(void)
{
    for (int index = 0; index < registered_device_count; index++) {
        device_t *device = registered_devices[index];
        if (!device->enabled || device->operations->thread_main == NULL) {
            continue;
        }

        atomic_store(&device->stop_requested, false);
        int error = pthread_create(&device->thread, NULL, device_thread_entry, device);
        if (error != 0) {
            fprintf(stderr, "Cannot start thread for %s: %s\n", device->name, strerror(error));
            continue;
        }
        device->thread_started = true;
    }
}

void device_stop_all(void)
{
    /* Ask every thread to stop first, then wait for them, so they shut down in parallel. */
    for (int index = 0; index < registered_device_count; index++) {
        device_t *device = registered_devices[index];
        if (!device->thread_started) {
            continue;
        }
        atomic_store(&device->stop_requested, true);
        if (device->operations->wake_thread != NULL) {
            device->operations->wake_thread(device);
        }
    }

    for (int index = 0; index < registered_device_count; index++) {
        device_t *device = registered_devices[index];
        if (!device->thread_started) {
            continue;
        }
        pthread_join(device->thread, NULL);
        device->thread_started = false;
    }
}

/* ---- Configuration -------------------------------------------------------- */

static bool parse_option_number(const char *option_name, const char *option_value, uint32_t *number)
{
    if (option_value == NULL) {
        fprintf(stderr, "Option %s needs a value (%s=...)\n", option_name, option_name);
        return false;
    }
    if (!parse_number(option_value, number)) {
        fprintf(stderr, "Invalid number for %s: %s\n", option_name, option_value);
        return false;
    }
    return true;
}

static bool set_register_base(device_t *device, uint32_t new_base)
{
    uint32_t io_page_end = IO_PAGE_BASE + IO_PAGE_SIZE_WORDS;
    if (new_base < IO_PAGE_BASE || new_base + device->register_count > io_page_end) {
        fprintf(stderr, "Address must place all %u registers of %s within %05X-%05X\n",
                device->register_count, device->name, IO_PAGE_BASE, io_page_end - 1);
        return false;
    }

    physical_address_t old_base = device->register_base;
    device->register_base = new_base;
    if (!device_rebuild_io_map()) {
        device->register_base = old_base;
        device_rebuild_io_map();
        return false;
    }
    return true;
}

static bool set_enabled(device_t *device, bool enabled)
{
    bool was_enabled = device->enabled;
    device->enabled = enabled;
    if (!enabled) {
        interrupt_cancel(device);
    }
    if (!device_rebuild_io_map()) {
        device->enabled = was_enabled;
        device_rebuild_io_map();
        return false;
    }
    return true;
}

bool device_set_option(device_t *device, const char *option_name, const char *option_value)
{
    uint32_t number;

    if (names_equal(option_name, "enabled")) {
        return set_enabled(device, true);
    }
    if (names_equal(option_name, "disabled")) {
        return set_enabled(device, false);
    }
    if (names_equal(option_name, "address")) {
        if (!parse_option_number(option_name, option_value, &number)) {
            return false;
        }
        return set_register_base(device, number);
    }
    if (names_equal(option_name, "level")) {
        if (!parse_option_number(option_name, option_value, &number)) {
            return false;
        }
        /* A CPU takes a request only if the level is above its priority, so level 0 could never be taken. */
        if (number < 1 || number >= INTERRUPT_LEVEL_COUNT) {
            fprintf(stderr, "Interrupt level must be 1 to %d\n", INTERRUPT_LEVEL_COUNT - 1);
            return false;
        }
        interrupt_cancel(device);
        device->interrupt_level = (int)number;
        return true;
    }
    if (names_equal(option_name, "vector")) {
        if (!parse_option_number(option_name, option_value, &number)) {
            return false;
        }
        if (number > 0xFFFF) {
            fprintf(stderr, "Interrupt vector must fit in 16 bits\n");
            return false;
        }
        device->interrupt_vector = (word_t)number;
        return true;
    }

    if (device->operations->set_option != NULL) {
        return device->operations->set_option(device, option_name, option_value);
    }
    fprintf(stderr, "%s has no option %s\n", device->name, option_name);
    return false;
}

void device_show(device_t *device, FILE *output)
{
    fprintf(output, "%s: %s, %s\n", device->name, device->description,
            device->enabled ? "enabled" : "disabled");
    fprintf(output, "  registers %05X-%05X, interrupt level %d, vector %04X\n",
            device->register_base, device->register_base + device->register_count - 1,
            device->interrupt_level, device->interrupt_vector);
    if (device->operations->show != NULL) {
        device->operations->show(device, output);
    }
}

/* ---- Helpers for device threads ------------------------------------------- */

bool device_should_stop(device_t *device)
{
    return atomic_load(&device->stop_requested);
}

static bool time_is_before(const struct timespec *first, const struct timespec *second)
{
    if (first->tv_sec != second->tv_sec) {
        return first->tv_sec < second->tv_sec;
    }
    return first->tv_nsec < second->tv_nsec;
}

bool device_sleep_until(device_t *device, const struct timespec *deadline)
{
    while (!device_should_stop(device)) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (!time_is_before(&now, deadline)) {
            return true;
        }

        /* Sleep until the deadline, or for one check interval, whichever is sooner. */
        struct timespec wake_time = now;
        wake_time.tv_nsec += STOP_CHECK_INTERVAL_NANOSECONDS;
        if (wake_time.tv_nsec >= 1000000000L) {
            wake_time.tv_sec += 1;
            wake_time.tv_nsec -= 1000000000L;
        }
        if (time_is_before(deadline, &wake_time)) {
            wake_time = *deadline;
        }

        int error;
        do {
            error = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake_time, NULL);
        } while (error == EINTR);
    }
    return false;
}
