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
    record.supervisor_return = (control & ACTIVATION_SUPERVISOR_RETURN) != 0;
    record.far_return = (control & ACTIVATION_FAR_RETURN) != 0;
    record.return_code_byte = (control & ACTIVATION_CODE_BYTE) != 0;
    record.return_code_selector = (uint8_t)(control & ACTIVATION_CODE_SELECTOR_MASK);
    return record;
}

void activation_record_to_words(const activation_record_t *record, word_t *words)
{
    word_t control = record->return_code_selector; /* reserved bits stay 0 */
    if (record->supervisor_return) {
        control |= ACTIVATION_SUPERVISOR_RETURN;
    }
    if (record->far_return) {
        control |= ACTIVATION_FAR_RETURN;
    }
    if (record->return_code_byte) {
        control |= ACTIVATION_CODE_BYTE;
    }

    words[WORD_RETURN_PROGRAM_COUNTER] = record->return_program_counter;
    words[WORD_RETURN_FRAME_POINTER] = record->return_frame_pointer;
    words[WORD_RETURN_CONTROL] = control;
}
