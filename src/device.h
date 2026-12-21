/*
 * device.h - The common device interface and the device registry.
 *
 * Every device is a device_t. The fields in device_t are the same for all
 * devices; anything a particular kind of device needs lives in its own state
 * structure, reached through `device_state`. Behaviour is supplied through
 * a table of function pointers (device_operations_t). Any operation a
 * device does not need may be NULL.
 *
 * Each device that has a `thread_main` runs in its own POSIX thread while
 * the machine is running. The framework starts the thread when the machine
 * starts and stops it when the machine stops:
 *   - thread_main should loop until device_should_stop() returns true;
 *   - if thread_main can block (for example on a condition variable),
 *     wake_thread must make it return from that wait so it can see the
 *     stop request.
 *
 * read_register and write_register are called from CPU threads, so a
 * device whose own thread shares state with them must use a lock.
 */
#ifndef DEVICE_H
#define DEVICE_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>

#include "ultramini.h"

typedef struct device device_t;

typedef struct device_operations {
    /* Return the device to its power-on state. */
    void (*reset)(device_t *device);

    /* Body of the device's thread, and a way to wake it so it can stop. */
    void (*thread_main)(device_t *device);
    void (*wake_thread)(device_t *device);

    /* Register access. register_index counts from the device's register_base.
       Return false if there is no register at that index. */
    bool (*read_register)(device_t *device, unsigned register_index, word_t *value);
    bool (*write_register)(device_t *device, unsigned register_index, word_t value);

    /* Connect or disconnect a host file (disk image, log file...). */
    bool (*attach)(device_t *device, const char *file_name);
    void (*detach)(device_t *device);

    /* Device-specific "set" options. value is NULL for options without "=value".
       Return false (after printing a message) if the option is not valid. */
    bool (*set_option)(device_t *device, const char *option_name, const char *option_value);

    /* Print device-specific state for the "show" command. */
    void (*show)(device_t *device, FILE *output);

    /* Free device_state. */
    void (*destroy)(device_t *device);
} device_operations_t;

#define DEVICE_NAME_LENGTH 16

struct device {
    char name[DEVICE_NAME_LENGTH];
    const char *description;
    const device_operations_t *operations;
    void *device_state;

    /* Configuration, changed only while the machine is stopped. */
    bool enabled;
    physical_address_t register_base;
    unsigned register_count;
    int interrupt_level;     /* 1 to 15 */
    word_t interrupt_vector;

    /* Interrupt request state; owned by the interrupt controller (interrupt.c). */
    bool interrupt_requested;

    /* Thread management, owned by the framework. */
    pthread_t thread;
    bool thread_started;
    atomic_bool stop_requested;
};

/* Allocate a device with the common fields filled in. */
device_t *device_allocate(const char *name, const char *description,
                          const device_operations_t *operations, void *device_state,
                          physical_address_t register_base, unsigned register_count,
                          int interrupt_level, word_t interrupt_vector);

/* The registry. Registration order is also interrupt priority order within a level. */
bool device_register(device_t *device);
device_t *device_find(const char *name);
int device_count(void);
device_t *device_get(int index);
void device_destroy_all(void);

/* Rebuild the I/O page map from every enabled device. Prints an error and
   returns false if two devices' registers overlap. */
bool device_rebuild_io_map(void);

/* Register access by physical address, used by memory.c. */
bool device_read_register(physical_address_t address, word_t *value);
bool device_write_register(physical_address_t address, word_t value);
bool device_has_register(physical_address_t address);

/* Machine-wide device control. */
void device_reset_all(void);
void device_start_all(void);
void device_stop_all(void);

/* Handles the common options (enabled, disabled, address, level, vector)
   and passes anything else to the device's set_option. */
bool device_set_option(device_t *device, const char *option_name, const char *option_value);
void device_show(device_t *device, FILE *output);

/* Helpers for device threads. */
bool device_should_stop(device_t *device);
/* Sleep until `deadline` (CLOCK_MONOTONIC), waking early if the device is asked
   to stop. Returns false if it was asked to stop. */
bool device_sleep_until(device_t *device, const struct timespec *deadline);

#endif /* DEVICE_H */
