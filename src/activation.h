/*
 * activation.h - Procedure call activation records.
 *
 * An activation record is a 3-word stack value tagged TAG_ACTIVATION_RECORD.
 * Like every multi-word value, its first word (the tagged one) is on top:
 *   word 0  return program counter (PC)
 *   word 1  return frame pointer: the base of the stack, or the previous
 *           activation record
 *   word 2  return control, bits numbered from the MSB:
 *             bits 0-6   reserved
 *             bit 7      CB: return code byte
 *             bits 8-15  return code selector (CSEL)
 *
 * Every call records the caller's CSEL and every return restores it, so a
 * return comes back to the right place even if the procedure's code ran
 * across a 64K boundary (PC carries into CSEL).
 */
#ifndef ACTIVATION_H
#define ACTIVATION_H

#include "acr200.h"

#define ACTIVATION_RECORD_WORDS 3

#define ACTIVATION_CODE_BYTE          WORD_BIT(7)
#define ACTIVATION_CODE_SELECTOR_MASK 0x00FFu

typedef struct {
    word_t return_program_counter;
    word_t return_frame_pointer;
    bool return_code_byte;          /* the CB to return to */
    uint8_t return_code_selector;
} activation_record_t;

/*
 * An interrupt record (tag TAG_INTERRUPT_RECORD, 6 words) is the activation
 * record of a trap, a hardware interrupt or a call through a privileged
 * gate. It saves everything the interrupted code needs back:
 *   word 0  return PC
 *   word 1  return FP
 *   word 2  return control: CB (bit 7) and the return CSEL (bits 8-15);
 *           bits 0-6 reserved
 *   word 3  old SP  } the old stack top, laid out as a far pointer
 *   word 4  old SSEL}  (SSEL in the low byte)
 *   word 5  PSW at the time of entry
 * Returning through it restores all of these, including the stack.
 */
#define INTERRUPT_RECORD_WORDS 6

typedef struct {
    word_t return_program_counter;
    word_t return_frame_pointer;
    bool return_code_byte;
    uint8_t return_code_selector;
    word_t old_stack_pointer;
    uint8_t old_stack_selector;
    word_t program_status_word;
} interrupt_record_t;

interrupt_record_t interrupt_record_from_words(const word_t *words);
void interrupt_record_to_words(const interrupt_record_t *record, word_t *words);

/* `words` is ACTIVATION_RECORD_WORDS long, in stack order (word 0 first). */
activation_record_t activation_record_from_words(const word_t *words);
void activation_record_to_words(const activation_record_t *record, word_t *words);

#endif /* ACTIVATION_H */
