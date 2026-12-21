/*
 * machine.c - The whole machine: its CPUs, run control and breakpoints.
 */
#include "machine.h"

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "console.h"
#include "device.h"
#include "devices/devices.h"
#include "interrupt.h"
#include "isa.h"
#include "memory.h"

/* How often the console thread checks for SIGINT while the machine runs. */
#define RUN_CONTROL_POLL_MILLISECONDS 50

machine_t machine;

static volatile sig_atomic_t interrupt_signal_received = 0;

static void handle_interrupt_signal(int signal_number)
{
    (void)signal_number;
    interrupt_signal_received = 1;
}

static bool install_signal_handler(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = handle_interrupt_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    return sigaction(SIGINT, &action, NULL) == 0;
}

/* ---- Setup ------------------------------------------------------------------ */

static bool create_standard_devices(void)
{
    device_t *standard_devices[] = {
        tty_create("tty0"),
        rtc_create("rtc0"),
        disk_create("disk0"),
    };
    int standard_device_count = sizeof standard_devices / sizeof standard_devices[0];

    for (int index = 0; index < standard_device_count; index++) {
        if (standard_devices[index] == NULL) {
            fprintf(stderr, "Out of memory creating devices\n");
            return false;
        }
        if (!device_register(standard_devices[index])) {
            return false;
        }
    }
    return device_rebuild_io_map();
}

bool machine_initialize(void)
{
    memset(&machine, 0, sizeof machine);
    pthread_mutex_init(&machine.run_control_lock, NULL);
    pthread_cond_init(&machine.run_control_changed, NULL);
    atomic_init(&machine.stop_requested, false);

    if (!memory_initialize()) {
        fprintf(stderr, "Cannot allocate memory for the emulated machine\n");
        return false;
    }
    isa_initialize();

    machine.cpu_count = 1;
    for (int index = 0; index < MAXIMUM_CPUS; index++) {
        cpu_initialize(&machine.cpus[index], index);
    }

    if (!create_standard_devices()) {
        return false;
    }
    interrupt_initialize();

    if (!install_signal_handler()) {
        fprintf(stderr, "Cannot install SIGINT handler\n");
        return false;
    }

    machine_reset();
    return true;
}

void machine_shutdown(void)
{
    device_destroy_all();
    memory_shutdown();
    pthread_cond_destroy(&machine.run_control_changed);
    pthread_mutex_destroy(&machine.run_control_lock);
}

void machine_reset(void)
{
    for (int index = 0; index < MAXIMUM_CPUS; index++) {
        cpu_reset(&machine.cpus[index]);
    }
    interrupt_reset();
    device_reset_all();
}

bool machine_set_cpu_count(int cpu_count)
{
    if (cpu_count < 1 || cpu_count > MAXIMUM_CPUS) {
        return false;
    }
    machine.cpu_count = cpu_count;
    return true;
}

/* ---- Stop requests ------------------------------------------------------- */

/* Caller must hold run_control_lock. Keeps the first reason given. */
static void record_stop_reason(const char *reason)
{
    if (machine.stop_reason[0] == '\0') {
        snprintf(machine.stop_reason, sizeof machine.stop_reason, "%s", reason);
    }
    atomic_store(&machine.stop_requested, true);
    pthread_cond_broadcast(&machine.run_control_changed);
}

void machine_request_stop(const char *format, ...)
{
    char reason[STOP_REASON_LENGTH];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(reason, sizeof reason, format, arguments);
    va_end(arguments);

    pthread_mutex_lock(&machine.run_control_lock);
    record_stop_reason(reason);
    pthread_mutex_unlock(&machine.run_control_lock);
}

bool machine_stop_requested(void)
{
    return atomic_load_explicit(&machine.stop_requested, memory_order_relaxed);
}

void machine_cpu_halted(cpu_t *cpu)
{
    (void)cpu;
    pthread_mutex_lock(&machine.run_control_lock);
    machine.running_cpu_count--;
    pthread_cond_broadcast(&machine.run_control_changed);
    pthread_mutex_unlock(&machine.run_control_lock);
}

/* ---- Running ---------------------------------------------------------------- */

static void clear_stop_state(void)
{
    pthread_mutex_lock(&machine.run_control_lock);
    atomic_store(&machine.stop_requested, false);
    machine.stop_reason[0] = '\0';
    machine.running_cpu_count = 0;
    pthread_mutex_unlock(&machine.run_control_lock);
    interrupt_signal_received = 0;
}

static void start_cpu_threads(void)
{
    for (int index = 0; index < machine.cpu_count; index++) {
        cpu_t *cpu = &machine.cpus[index];
        if (cpu_get_run_state(cpu) == CPU_HALTED) {
            continue;
        }

        cpu->skip_breakpoint_once = true;
        cpu_set_run_state(cpu, CPU_RUNNING);

        /* Count the CPU before its thread starts, so a quick HALT cannot make the count negative. */
        pthread_mutex_lock(&machine.run_control_lock);
        machine.running_cpu_count++;
        pthread_mutex_unlock(&machine.run_control_lock);

        int error = pthread_create(&cpu->thread, NULL, cpu_thread_main, cpu);
        if (error != 0) {
            fprintf(stderr, "Cannot start thread for cpu%d: %s\n", index, strerror(error));
            cpu_set_run_state(cpu, CPU_STOPPED);
            pthread_mutex_lock(&machine.run_control_lock);
            machine.running_cpu_count--;
            pthread_mutex_unlock(&machine.run_control_lock);
            continue;
        }
        cpu->thread_started = true;
    }
}

static void wait_until_machine_should_stop(void)
{
    pthread_mutex_lock(&machine.run_control_lock);

    while (!atomic_load(&machine.stop_requested) && machine.running_cpu_count > 0) {
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += RUN_CONTROL_POLL_MILLISECONDS * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec += 1;
            deadline.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&machine.run_control_changed, &machine.run_control_lock, &deadline);

        if (interrupt_signal_received) {
            record_stop_reason("Interrupted (SIGINT)");
        }
    }

    pthread_mutex_unlock(&machine.run_control_lock);
}

static void stop_cpu_threads(void)
{
    atomic_store(&machine.stop_requested, true);

    for (int index = 0; index < machine.cpu_count; index++) {
        cpu_t *cpu = &machine.cpus[index];
        if (!cpu->thread_started) {
            continue;
        }
        pthread_join(cpu->thread, NULL);
        cpu->thread_started = false;
        if (cpu_get_run_state(cpu) == CPU_RUNNING) {
            cpu_set_run_state(cpu, CPU_STOPPED);
        }
    }
}

static void report_stop(void)
{
    if (machine.stop_reason[0] != '\0') {
        printf("\n%s\n", machine.stop_reason);
    } else {
        printf("\nAll CPUs halted\n");
    }

    for (int index = 0; index < machine.cpu_count; index++) {
        cpu_t *cpu = &machine.cpus[index];
        char address_text[16];
        format_code_address(cpu_get_code_address(cpu), address_text, sizeof address_text);
        printf("  cpu%d: %-7s at %s\n", index, cpu_run_state_name(cpu_get_run_state(cpu)), address_text);
    }
}

void machine_go(void)
{
    clear_stop_state();

    /* "go" resumes CPU 0 after a HALT, as on a front panel. Other CPUs stay halted. */
    if (cpu_get_run_state(&machine.cpus[0]) == CPU_HALTED) {
        cpu_set_run_state(&machine.cpus[0], CPU_STOPPED);
    }

    console_enter_run_mode();
    device_start_all();
    start_cpu_threads();

    wait_until_machine_should_stop();

    stop_cpu_threads();
    device_stop_all();
    console_leave_run_mode();
    report_stop();
}

void machine_step(cpu_t *cpu, unsigned count)
{
    clear_stop_state();

    if (cpu_get_run_state(cpu) == CPU_HALTED) {
        cpu_set_run_state(cpu, CPU_STOPPED);
    }

    for (unsigned step_number = 0; step_number < count; step_number++) {
        cpu_step_result_t result = cpu_step(cpu, false);

        if (result == STEP_HALTED) {
            cpu_set_run_state(cpu, CPU_HALTED);
            printf("cpu%d halted\n", cpu->cpu_id);
            break;
        }
        if (result == STEP_STOP) {
            printf("%s\n", machine.stop_reason);
            break;
        }
    }

    char address_text[16];
    format_code_address(cpu_get_code_address(cpu), address_text, sizeof address_text);
    printf("cpu%d: at %s\n", cpu->cpu_id, address_text);
}

/* ---- Breakpoints ------------------------------------------------------------ */

bool machine_is_breakpoint(code_address_t address)
{
    for (int index = 0; index < machine.breakpoint_count; index++) {
        if (machine.breakpoints[index] == address) {
            return true;
        }
    }
    return false;
}

bool machine_add_breakpoint(code_address_t address)
{
    if (machine_is_breakpoint(address)) {
        return true;
    }
    if (machine.breakpoint_count >= MAXIMUM_BREAKPOINTS) {
        return false;
    }
    machine.breakpoints[machine.breakpoint_count] = address;
    machine.breakpoint_count++;
    return true;
}

bool machine_remove_breakpoint(code_address_t address)
{
    for (int index = 0; index < machine.breakpoint_count; index++) {
        if (machine.breakpoints[index] == address) {
            /* Move the last breakpoint into this slot. */
            machine.breakpoint_count--;
            machine.breakpoints[index] = machine.breakpoints[machine.breakpoint_count];
            return true;
        }
    }
    return false;
}

void machine_remove_all_breakpoints(void)
{
    machine.breakpoint_count = 0;
}
