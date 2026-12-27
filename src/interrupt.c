/*
 * interrupt.c - The interrupt controller.
 */
#include "interrupt.h"

#include <pthread.h>
#include <stdatomic.h>

#include "machine.h"

static pthread_mutex_t controller_lock = PTHREAD_MUTEX_INITIALIZER;

/* Number of pending requests at each level. Protected by controller_lock. */
static int pending_request_count[INTERRUPT_LEVEL_COUNT];

/*
 * Bit N is set while at least one request is pending at level N. CPUs read
 * this without the lock on every instruction, so the common case (nothing
 * pending above my priority) costs one atomic load.
 */
static atomic_uint pending_level_mask;

static void update_pending_level_mask(int level)
{
    unsigned level_bit = 1u << level;
    if (pending_request_count[level] > 0) {
        atomic_fetch_or(&pending_level_mask, level_bit);
    } else {
        atomic_fetch_and(&pending_level_mask, ~level_bit);
    }
}

void interrupt_initialize(void)
{
    atomic_init(&pending_level_mask, 0);
    interrupt_reset();
}

void interrupt_reset(void)
{
    pthread_mutex_lock(&controller_lock);
    for (int level = 0; level < INTERRUPT_LEVEL_COUNT; level++) {
        pending_request_count[level] = 0;
    }
    for (int index = 0; index < device_count(); index++) {
        device_get(index)->interrupt_requested = false;
    }
    atomic_store(&pending_level_mask, 0);
    pthread_mutex_unlock(&controller_lock);
}

void interrupt_request(device_t *device)
{
    pthread_mutex_lock(&controller_lock);
    if (device->enabled && !device->interrupt_requested) {
        device->interrupt_requested = true;
        pending_request_count[device->interrupt_level]++;
        update_pending_level_mask(device->interrupt_level);
    }
    pthread_mutex_unlock(&controller_lock);
}

void interrupt_cancel(device_t *device)
{
    pthread_mutex_lock(&controller_lock);
    if (device->interrupt_requested) {
        device->interrupt_requested = false;
        pending_request_count[device->interrupt_level]--;
        update_pending_level_mask(device->interrupt_level);
    }
    pthread_mutex_unlock(&controller_lock);
}

/* Highest level with a pending request that is above `priority`, or -1. */
static int highest_pending_level_above(int priority)
{
    for (int level = INTERRUPT_LEVEL_COUNT - 1; level > priority; level--) {
        if (pending_request_count[level] > 0) {
            return level;
        }
    }
    return -1;
}

/*
 * True if `cpu` is the CPU that should take a request at `level`: no other
 * running CPU with EIE set that could take it has a lower priority, or the same priority
 * and a lower id.
 */
static bool cpu_is_chosen_for_level(cpu_t *cpu, int level)
{
    int my_priority = cpu_get_priority(cpu);

    for (int index = 0; index < machine.cpu_count; index++) {
        cpu_t *other_cpu = &machine.cpus[index];
        if (other_cpu == cpu || cpu_get_run_state(other_cpu) != CPU_RUNNING) {
            continue;
        }
        if (!cpu_psw_flag(other_cpu, PSW_INTERRUPT_ENABLE)) {
            continue; /* external interrupts disabled: it takes nothing */
        }

        int other_priority = cpu_get_priority(other_cpu);
        if (other_priority >= level) {
            continue; /* it could not take this request */
        }
        if (other_priority < my_priority) {
            return false;
        }
        if (other_priority == my_priority && other_cpu->cpu_id < cpu->cpu_id) {
            return false;
        }
    }
    return true;
}

static device_t *first_requesting_device_at_level(int level)
{
    for (int index = 0; index < device_count(); index++) {
        device_t *device = device_get(index);
        if (device->interrupt_requested && device->interrupt_level == level) {
            return device;
        }
    }
    return NULL;
}

bool interrupt_is_pending(cpu_t *cpu)
{
    /* With EIE clear, a CPU takes no external interrupts at all. */
    if (!cpu_psw_flag(cpu, PSW_INTERRUPT_ENABLE)) {
        return false;
    }

    /* Without the lock: anything pending above this CPU's priority? */
    int priority = cpu_get_priority(cpu);
    return atomic_load_explicit(&pending_level_mask, memory_order_relaxed) >> (priority + 1) != 0;
}

bool interrupt_acknowledge(cpu_t *cpu, int *level, word_t *vector)
{
    if (!interrupt_is_pending(cpu)) {
        return false;
    }

    int priority = cpu_get_priority(cpu);
    bool acknowledged = false;
    pthread_mutex_lock(&controller_lock);

    int pending_level = highest_pending_level_above(priority);
    if (pending_level >= 0 && cpu_is_chosen_for_level(cpu, pending_level)) {
        device_t *device = first_requesting_device_at_level(pending_level);
        if (device != NULL) {
            device->interrupt_requested = false;
            pending_request_count[pending_level]--;
            update_pending_level_mask(pending_level);

            *level = pending_level;
            *vector = device->interrupt_vector;
            acknowledged = true;
        }
    }

    pthread_mutex_unlock(&controller_lock);
    return acknowledged;
}
