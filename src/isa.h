/*
 * isa.h - Everything that depends on the instruction set.
 *
 * The instruction set is not defined yet. This file is the place for it:
 * instruction decoding and execution, and what happens on a trap or an
 * interrupt. The current contents are placeholders (see isa.c).
 */
#ifndef ISA_H
#define ISA_H

#include "cpu.h"

void isa_initialize(void);

/* Execute the instruction whose opcode syllable has just been fetched; CSEL:PC/CB
   already points past it, at any operand syllables. */
cpu_step_result_t isa_execute(cpu_t *cpu, uint8_t opcode);

/* Enter the trap handler for `trap`. */
cpu_step_result_t isa_take_trap(cpu_t *cpu, trap_t trap);

/* Enter the handler for an interrupt that has been acknowledged. */
cpu_step_result_t isa_take_interrupt(cpu_t *cpu, int level, word_t vector);

#endif /* ISA_H */
