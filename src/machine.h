/*
 * machine.h - The whole machine: its CPUs, run control and breakpoints.
 *
 * Run control
 * -----------
 * The console thread calls machine_go(), which starts one thread per CPU
 * and one per device, then waits. The machine keeps running until one of:
 *   - something calls machine_request_stop() (Ctrl-E at the console, a
 *     breakpoint, a trap the emulator cannot handle yet, ...);
 *   - SIGINT is received;
 *   - every CPU has halted.
 * Then every CPU thread and device thread is stopped and joined, and
 * machine_go() returns to the console.
 *
 * Configuration (CPU count, breakpoints, device settings) is changed only
 * while the machine is stopped, so the running threads read it without locks.
 */
#ifndef MACHINE_H
#define MACHINE_H

#include <pthread.h>
#include <stdatomic.h>

#include "cpu.h"

#define MAXIMUM_BREAKPOINTS 64
#define STOP_REASON_LENGTH  256

typedef struct machine {
    cpu_t cpus[MAXIMUM_CPUS];
    int cpu_count;

    /* Run control */
    pthread_mutex_t run_control_lock;
    pthread_cond_t run_control_changed;
    atomic_bool stop_requested;
    int running_cpu_count;                 /* protected by run_control_lock */
    char stop_reason[STOP_REASON_LENGTH];  /* protected by run_control_lock */

    /* Breakpoints on instruction syllables (checked by every CPU) */
    code_address_t breakpoints[MAXIMUM_BREAKPOINTS];
    int breakpoint_count;
} machine_t;

extern machine_t machine;

bool machine_initialize(void);
void machine_shutdown(void);

/* Reset every CPU, every device and the interrupt controller. */
void machine_reset(void);
bool machine_set_cpu_count(int cpu_count);

/* Run until stopped; prints why it stopped. */
void machine_go(void);

/* Execute `count` instructions on one CPU, in the console thread. Devices do not run. */
void machine_step(cpu_t *cpu, unsigned count);

/* Callable from any thread. The first reason given is the one reported. */
void machine_request_stop(const char *format, ...) __attribute__((format(printf, 1, 2)));
bool machine_stop_requested(void);
void machine_cpu_halted(cpu_t *cpu);

/* Breakpoints */
bool machine_is_breakpoint(code_address_t address);
bool machine_add_breakpoint(code_address_t address);
bool machine_remove_breakpoint(code_address_t address);
void machine_remove_all_breakpoints(void);

#endif /* MACHINE_H */
