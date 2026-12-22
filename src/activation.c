/*
 * activation.c - Procedure call activation records.
 */
#include "activation.h"

enum {
    WORD_RETURN_PROGRAM_COUNTER = 0,
    WORD_RETURN_FRAME_POINTER   = 1,
    WORD_RETURN_CONTROL         = 2,
};

activation_record_t activation_record_from_words(const word_t *words)
{
    word_t control = words[WORD_RETURN_CONTROL];

    activation_record_t record;
    record.return_program_counter = words[WORD_RETURN_PROGRAM_COUNTER];
    record.return_frame_pointer = words[WORD_RETURN_FRAME_POINTER];
    record.return_code_byte = (control & ACTIVATION_CODE_BYTE) != 0;
    record.return_code_selector = (uint8_t)(control & ACTIVATION_CODE_SELECTOR_MASK);
    return record;
}

void activation_record_to_words(const activation_record_t *record, word_t *words)
{
    word_t control = record->return_code_selector; /* reserved bits stay 0 */
    if (record->return_code_byte) {
        control |= ACTIVATION_CODE_BYTE;
    }

    words[WORD_RETURN_PROGRAM_COUNTER] = record->return_program_counter;
    words[WORD_RETURN_FRAME_POINTER] = record->return_frame_pointer;
    words[WORD_RETURN_CONTROL] = control;
}

interrupt_record_t interrupt_record_from_words(const word_t *words)
{
    interrupt_record_t record;
    record.return_program_counter = words[0];
    record.return_frame_pointer = words[1];
    record.return_code_byte = (words[2] & ACTIVATION_CODE_BYTE) != 0;
    record.return_code_selector = (uint8_t)(words[2] & ACTIVATION_CODE_SELECTOR_MASK);
    record.old_stack_pointer = words[3];
    record.old_stack_selector = (uint8_t)(words[4] & 0xFFu);
    record.program_status_word = words[5];
    return record;
}

void interrupt_record_to_words(const interrupt_record_t *record, word_t *words)
{
    word_t control = record->return_code_selector; /* reserved bits stay 0 */
    if (record->return_code_byte) {
        control |= ACTIVATION_CODE_BYTE;
    }
    words[0] = record->return_program_counter;
    words[1] = record->return_frame_pointer;
    words[2] = control;
    words[3] = record->old_stack_pointer;
    words[4] = record->old_stack_selector;
    words[5] = record->program_status_word;
}
