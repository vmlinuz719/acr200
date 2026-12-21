/*
 * activation.h - Procedure call activation records.
 *
 * An activation record is a 3-word stack value tagged TAG_ACTIVATION_RECORD.
 * Like every multi-word value, its first word (the tagged one) is on top:
 *   word 0  return program counter (PC)
 *   word 1  return frame pointer: the base of the stack, or the previous
 *           activation record
 *   word 2  return control, bits numbered from the MSB:
 *             bits 0-4   reserved
 *             bit 5      SR: supervisor return; returning drops the CPU out
 *                        of supervisor mode (set by a far call that entered
 *                        supervisor mode from user mode)
 *             bit 6      FR: far return
 *             bit 7      CB: return code byte
 *             bits 8-15  return code selector (CSEL)
 *
 * A return with FR set is a far return and loads the return CSEL. With FR
 * clear the return CSEL is ignored for now.
 */
#ifndef ACTIVATION_H
#define ACTIVATION_H

#include "ultramini.h"

#define ACTIVATION_RECORD_WORDS 3

#define ACTIVATION_SUPERVISOR_RETURN  WORD_BIT(5)
#define ACTIVATION_FAR_RETURN         WORD_BIT(6)
#define ACTIVATION_CODE_BYTE          WORD_BIT(7)
#define ACTIVATION_CODE_SELECTOR_MASK 0x00FFu

typedef struct {
    word_t return_program_counter;
    word_t return_frame_pointer;
    bool supervisor_return;         /* leave supervisor mode on return */
    bool far_return;
    bool return_code_byte;          /* the CB to return to */
    uint8_t return_code_selector;   /* used only when far_return is set */
} activation_record_t;

/* `words` is ACTIVATION_RECORD_WORDS long, in stack order (word 0 first). */
activation_record_t activation_record_from_words(const word_t *words);
void activation_record_to_words(const activation_record_t *record, word_t *words);

#endif /* ACTIVATION_H */
