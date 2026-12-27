/*
 * interrupt.h - The interrupt controller.
 *
 * There are 16 priority levels, 0 (lowest) to 15 (highest). A device
 * requests an interrupt at its configured level; the request stays pending
 * until a CPU acknowledges it or the device cancels it.
 *
 * Routing: a CPU may take a request whose level is above its current
 * priority (PSW bits 0-3), and only while EIE is set in its PSW. Among all
 * running CPUs that could take it, the request goes to
 * the one with the lowest priority; if several share that priority, it goes
 * to the one with the lowest CPU id.
 *
 * Within one level, devices are served in registration order.
 */
#ifndef INTERRUPT_H
#define INTERRUPT_H

#include "cpu.h"
#include "device.h"

void interrupt_initialize(void);
void interrupt_reset(void);

/* Called by devices. Safe from any thread. */
void interrupt_request(device_t *device);
void interrupt_cancel(device_t *device);

/*
 * True if a request that `cpu` could take is pending. Another CPU may still
 * be the one that takes it. Cheap: long instructions poll this.
 */
bool interrupt_is_pending(cpu_t *cpu);

/*
 * Called by a CPU between instructions. If there is a request this CPU
 * should take, removes it and returns true with its level and vector.
 */
bool interrupt_acknowledge(cpu_t *cpu, int *level, word_t *vector);

#endif /* INTERRUPT_H */
