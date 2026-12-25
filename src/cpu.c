/*
 * cpu.c - Processor state, the instruction cycle and CPU threads.
 */
#include "cpu.h"

#include <stdio.h>

#include "interrupt.h"
#include "isa.h"
#include "machine.h"
#include "memory.h"
#include "mmu.h"


void cpu_initialize(cpu_t *cpu, int cpu_id)
{
    cpu->cpu_id = cpu_id;
    atomic_init(&cpu->program_status_word, 0);
    atomic_init(&cpu->run_state, CPU_STOPPED);
    cpu->thread_started = false;
    cpu_reset(cpu);
}

/*
 * After reset a CPU is in supervisor mode on the interrupt stack (IST set),
 * with external interrupts disabled, virtual memory off and priority 0. Except
 * for MCR every other register is 0, so it starts at 00:0000 byte 0. IST means
 * a trap during start-up pushes onto the stack in use (SSEL:SP) instead of
 * switching to ISSEL:ISP, which has not been set up yet. CPU 0 runs when the machine starts; the others stay
 * halted until something starts them (the mechanism is part of the ISA).
 */
void cpu_reset(cpu_t *cpu)
{
    cpu->program_counter = 0;
    cpu->code_selector = 0;
    cpu->stack_pointer = 0;
    cpu->frame_pointer = 0;
    cpu->stack_selector = 0;
    cpu->index = 0;
    cpu->index_selector = 0;
    cpu->page_directory_register = 0;
    cpu->math_control = MCR_ALL_EXCEPTIONS_MASKED; /* round to nearest even, no exception recorded */
    cpu->call_gate_table_page = 0;
    cpu->interrupt_stack_pointer = 0;
    cpu->interrupt_stack_selector = 0;
    cpu_set_psw(cpu, PSW_SUPERVISOR | PSW_INTERRUPT_STACK);
    cpu->current_task_context = NULL;

    cpu->instruction_address = 0;
    cpu->skip_breakpoint_once = false;
    cpu->instruction_count = 0;
    mmu_flush_tlb(cpu);

    if (cpu->cpu_id == 0) {
        cpu_set_run_state(cpu, CPU_STOPPED);
    } else {
        cpu_set_run_state(cpu, CPU_HALTED);
    }
}

cpu_step_result_t cpu_step(cpu_t *cpu, bool check_breakpoints)
{
    code_address_t code_address = cpu_get_code_address(cpu);

    if (check_breakpoints && !cpu->skip_breakpoint_once && machine_is_breakpoint(code_address)) {
        return STEP_BREAKPOINT;
    }
    cpu->skip_breakpoint_once = false;

    int interrupt_level;
    word_t interrupt_vector;
    if (interrupt_acknowledge(cpu, &interrupt_level, &interrupt_vector)) {
        return isa_take_interrupt(cpu, interrupt_level, interrupt_vector);
    }

    cpu->instruction_address = code_address;

    uint8_t opcode;
    trap_t trap;
    if (!cpu_fetch_syllable(cpu, &opcode, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    cpu->instruction_count++;
    return isa_execute(cpu, opcode);
}

void *cpu_thread_main(void *argument)
{
    cpu_t *cpu = argument;

    while (!machine_stop_requested()) {
        cpu_step_result_t result = cpu_step(cpu, true);

        if (result == STEP_CONTINUE) {
            continue;
        }
        if (result == STEP_HALTED) {
            cpu_set_run_state(cpu, CPU_HALTED);
            machine_cpu_halted(cpu);
            return NULL;
        }
        if (result == STEP_BREAKPOINT) {
            char address_text[16];
            format_code_address(cpu_get_code_address(cpu), address_text, sizeof address_text);
            machine_request_stop("cpu%d: breakpoint at %s", cpu->cpu_id, address_text);
        }
        /* STEP_BREAKPOINT or STEP_STOP: the stop reason has been recorded. */
        break;
    }
    return NULL;
}

/* ---- Registers -------------------------------------------------------------- */

code_address_t cpu_get_code_address(cpu_t *cpu)
{
    unsigned code_byte = cpu_psw_flag(cpu, PSW_CODE_BYTE) ? 1 : 0;
    return make_code_address(cpu->code_selector, cpu->program_counter, code_byte);
}

void cpu_set_code_address(cpu_t *cpu, code_address_t address)
{
    uint32_t word_address = (address >> 1) & VIRTUAL_ADDRESS_MASK;
    cpu->code_selector = (uint8_t)(word_address >> 16);
    cpu->program_counter = (word_t)(word_address & 0xFFFFu);
    cpu_set_psw_flag(cpu, PSW_CODE_BYTE, (address & 1u) != 0);
}

virtual_address_t cpu_get_index_address(cpu_t *cpu)
{
    return ((virtual_address_t)cpu->index_selector << 16) | cpu->index;
}

void cpu_set_index_address(cpu_t *cpu, virtual_address_t address)
{
    address &= VIRTUAL_ADDRESS_MASK;
    cpu->index_selector = (uint8_t)(address >> 16);
    cpu->index = (word_t)(address & 0xFFFFu);
}

static virtual_address_t selector_address(uint8_t selector, word_t offset)
{
    return ((virtual_address_t)selector << 16) | offset;
}

bool cpu_fetch_syllable(cpu_t *cpu, uint8_t *syllable, trap_t *trap)
{
    virtual_address_t word_address = selector_address(cpu->code_selector, cpu->program_counter);
    tagged_word_t code_word;
    if (!cpu_read_memory(cpu, word_address, ACCESS_EXECUTE, &code_word, trap)) {
        return false;
    }

    /* Syllables are big-endian: CB = 0 is bits 0-7 (the high byte), CB = 1 is bits 8-15. */
    bool second_syllable = cpu_psw_flag(cpu, PSW_CODE_BYTE);
    if (second_syllable) {
        *syllable = (uint8_t)(code_word.value & 0xFFu);
        /* Move on to the first syllable of the next word. CSEL:PC counts as
           one 24-bit address, so going past PC FFFF carries into CSEL. */
        virtual_address_t next_word = (selector_address(cpu->code_selector, cpu->program_counter) + 1)
                                      & VIRTUAL_ADDRESS_MASK;
        cpu->code_selector = (uint8_t)(next_word >> 16);
        cpu->program_counter = (word_t)(next_word & 0xFFFFu);
        cpu_set_psw_flag(cpu, PSW_CODE_BYTE, false);
    } else {
        *syllable = (uint8_t)(code_word.value >> 8);
        cpu_set_psw_flag(cpu, PSW_CODE_BYTE, true);
    }
    return true;
}

/* ---- Memory access through the MMU --------------------------------------- */

static void fill_in_trap(cpu_t *cpu, trap_t *trap, trap_reason_t reason, virtual_address_t address)
{
    trap->reason = reason;
    trap->faulting_address = address & VIRTUAL_ADDRESS_MASK;
    trap->instruction_address = cpu->instruction_address;
}

/* Every memory failure looks the same to the program: a bus error. */
static trap_reason_t trap_for_memory_status(memory_status_t status)
{
    if (status == MEMORY_OK) {
        return TRAP_NONE;
    }
    return TRAP_BUS_ERROR;
}

/* Address of word number `word_index` of a value that starts at `address`. */
static virtual_address_t value_word_address(virtual_address_t address, unsigned word_index, address_wrap_t wrap)
{
    if (wrap == WRAP_AT_16_BITS) {
        virtual_address_t selector_part = address & 0xFF0000u;
        virtual_address_t offset_part = (address + word_index) & 0xFFFFu;
        return selector_part | offset_part;
    }
    return (address + word_index) & VIRTUAL_ADDRESS_MASK;
}

bool cpu_read_memory(cpu_t *cpu, virtual_address_t address, access_type_t access,
                     tagged_word_t *value, trap_t *trap)
{
    physical_address_t physical_address;
    trap_reason_t reason = mmu_translate(cpu, address, access, &physical_address);
    if (reason == TRAP_NONE) {
        reason = trap_for_memory_status(physical_read(physical_address, value));
    }
    if (reason != TRAP_NONE) {
        fill_in_trap(cpu, trap, reason, address);
        return false;
    }
    return true;
}

bool cpu_write_memory(cpu_t *cpu, virtual_address_t address, tagged_word_t value, trap_t *trap)
{
    physical_address_t physical_address;
    trap_reason_t reason = mmu_translate(cpu, address, ACCESS_WRITE, &physical_address);
    if (reason == TRAP_NONE) {
        reason = trap_for_memory_status(physical_write(physical_address, value));
    }
    if (reason != TRAP_NONE) {
        fill_in_trap(cpu, trap, reason, address);
        return false;
    }
    return true;
}

/*
 * Stores are all or nothing: first every word is translated and checked,
 * and only then are any written. The physical addresses found by the check
 * are kept in a write plan, so the writes go straight to them instead of
 * translating every word a second time.
 */
#define MAXIMUM_WRITE_WORDS (2 * MAXIMUM_STACK_VALUE_WORDS) /* SWP and CPYP write two values */

typedef struct {
    unsigned word_count;
    virtual_address_t virtual_addresses[MAXIMUM_WRITE_WORDS];  /* for reporting a fault */
    physical_address_t physical_addresses[MAXIMUM_WRITE_WORDS];
} write_plan_t;

/* Translate and check `word_count` words from `address`, filling in `plan`. */
static bool plan_write(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                       unsigned word_count, write_plan_t *plan, trap_t *trap)
{
    plan->word_count = word_count;
    for (unsigned word_index = 0; word_index < word_count; word_index++) {
        virtual_address_t word_address = value_word_address(address, word_index, wrap);
        physical_address_t physical_address;
        trap_reason_t reason = mmu_translate(cpu, word_address, ACCESS_WRITE, &physical_address);
        if (reason == TRAP_NONE) {
            reason = trap_for_memory_status(physical_check(physical_address));
        }
        if (reason != TRAP_NONE) {
            fill_in_trap(cpu, trap, reason, word_address);
            return false;
        }
        plan->virtual_addresses[word_index] = word_address;
        plan->physical_addresses[word_index] = physical_address;
    }
    return true;
}

/*
 * Write a value with its tags through a plan, starting at word `first_word`
 * of the planned area. Only a device register that disappeared since the
 * check can still fail here.
 */
static bool write_through_plan(cpu_t *cpu, const write_plan_t *plan, unsigned first_word,
                               const word_t *words, unsigned word_count, word_tag_t type_tag, trap_t *trap)
{
    for (unsigned word_index = 0; word_index < word_count; word_index++) {
        unsigned plan_index = first_word + word_index;
        tagged_word_t tagged = make_tagged_word(words[word_index], tag_for_word_of_value(type_tag, word_index));
        trap_reason_t reason = trap_for_memory_status(physical_write(plan->physical_addresses[plan_index], tagged));
        if (reason != TRAP_NONE) {
            fill_in_trap(cpu, trap, reason, plan->virtual_addresses[plan_index]);
            return false;
        }
    }
    return true;
}

bool cpu_store_value(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                     const word_t *words, unsigned word_count, word_tag_t type_tag, trap_t *trap)
{
    write_plan_t plan;
    if (!plan_write(cpu, address, wrap, word_count, &plan, trap)) {
        return false;
    }
    return write_through_plan(cpu, &plan, 0, words, word_count, type_tag, trap);
}

bool cpu_store_separate_words(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                              const word_t *words, unsigned word_count, trap_t *trap)
{
    write_plan_t plan;
    if (!plan_write(cpu, address, wrap, word_count, &plan, trap)) {
        return false;
    }
    for (unsigned word_index = 0; word_index < word_count; word_index++) {
        if (!write_through_plan(cpu, &plan, word_index, &words[word_index], 1, TAG_WORD, trap)) {
            return false;
        }
    }
    return true;
}

/* Replace the bits set in `mask` in one word, leaving the others as they are. */
static memory_status_t write_masked_word(physical_address_t address, word_t value, word_t mask)
{
    if (mask == 0xFFFFu) {
        return physical_write(address, make_tagged_word(value, TAG_WORD));
    }

    tagged_word_t current;
    memory_status_t status = physical_read(address, &current);
    bool swapped = false;
    while (status == MEMORY_OK && !swapped) {
        word_t merged = (word_t)((current.value & (word_t)~mask) | (value & mask));
        tagged_word_t desired = make_tagged_word(merged, TAG_WORD);
        status = physical_compare_and_swap(address, current, desired, &current, &swapped);
        if (status == MEMORY_IO_NOT_ALLOWED) {
            return physical_write(address, desired); /* device registers have no compare-and-swap */
        }
    }
    return status;
}

bool cpu_store_masked_words(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                            const word_t *words, const word_t *masks, unsigned word_count, trap_t *trap)
{
    write_plan_t plan;
    if (!plan_write(cpu, address, wrap, word_count, &plan, trap)) {
        return false;
    }
    for (unsigned word_index = 0; word_index < word_count; word_index++) {
        memory_status_t status = write_masked_word(plan.physical_addresses[word_index],
                                                   words[word_index], masks[word_index]);
        if (status != MEMORY_OK) {
            fill_in_trap(cpu, trap, trap_for_memory_status(status), plan.virtual_addresses[word_index]);
            return false;
        }
    }
    return true;
}

bool cpu_load_words(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                    word_t *words, unsigned word_count, trap_t *trap)
{
    for (unsigned word_index = 0; word_index < word_count; word_index++) {
        tagged_word_t word;
        virtual_address_t word_address = value_word_address(address, word_index, wrap);
        if (!cpu_read_memory(cpu, word_address, ACCESS_READ, &word, trap)) {
            return false;
        }
        words[word_index] = word.value;
    }
    return true;
}

bool cpu_push_value(cpu_t *cpu, const word_t *words, unsigned word_count,
                    word_tag_t type_tag, trap_t *trap)
{
    word_t new_stack_pointer = (word_t)(cpu->stack_pointer - word_count);
    virtual_address_t new_top = selector_address(cpu->stack_selector, new_stack_pointer);

    if (!cpu_store_value(cpu, new_top, WRAP_AT_16_BITS, words, word_count, type_tag, trap)) {
        return false;
    }
    cpu->stack_pointer = new_stack_pointer;
    return true;
}

static virtual_address_t stack_top_address(cpu_t *cpu)
{
    return selector_address(cpu->stack_selector, cpu->stack_pointer);
}

/* Reads the first word of the stack value at `address` and works out its type and size. */
static bool read_value_header(cpu_t *cpu, virtual_address_t address, tagged_word_t *first_word,
                              unsigned *word_count, trap_t *trap)
{
    if (!cpu_read_memory(cpu, address, ACCESS_READ, first_word, trap)) {
        return false;
    }

    unsigned value_size = tag_value_size_in_words((word_tag_t)first_word->tag);

    /* Reserved and invalid tags have no size. Nor, for now, has the
       character slice, whose format is not defined yet. */
    if (value_size == 0 || value_size > MAXIMUM_STACK_VALUE_WORDS) {
        fill_in_trap(cpu, trap, TRAP_TYPE_ERROR, address);
        return false;
    }

    *word_count = value_size;
    return true;
}

/* Reads the whole stack value at `address`. */
static bool read_stack_value(cpu_t *cpu, virtual_address_t address, word_t *words,
                             unsigned *word_count, word_tag_t *type_tag, trap_t *trap)
{
    tagged_word_t first_word;
    unsigned value_size;
    if (!read_value_header(cpu, address, &first_word, &value_size, trap)) {
        return false;
    }

    words[0] = first_word.value;
    for (unsigned word_index = 1; word_index < value_size; word_index++) {
        virtual_address_t word_address = value_word_address(address, word_index, WRAP_AT_16_BITS);
        tagged_word_t word;
        if (!cpu_read_memory(cpu, word_address, ACCESS_READ, &word, trap)) {
            return false;
        }
        words[word_index] = word.value;
    }

    *word_count = value_size;
    *type_tag = (word_tag_t)first_word.tag;
    return true;
}

virtual_address_t cpu_stack_address(cpu_t *cpu, unsigned offset)
{
    return selector_address(cpu->stack_selector, (word_t)(cpu->stack_pointer + offset));
}

bool cpu_read_stack_value(cpu_t *cpu, unsigned offset, word_t *words, unsigned *word_count,
                          word_tag_t *type_tag, trap_t *trap)
{
    return read_stack_value(cpu, cpu_stack_address(cpu, offset), words, word_count, type_tag, trap);
}

bool cpu_stack_value_type(cpu_t *cpu, unsigned offset, word_tag_t *type_tag,
                          unsigned *word_count, trap_t *trap)
{
    tagged_word_t first_word;
    if (!read_value_header(cpu, cpu_stack_address(cpu, offset), &first_word, word_count, trap)) {
        return false;
    }
    *type_tag = (word_tag_t)first_word.tag;
    return true;
}

bool cpu_read_top_value(cpu_t *cpu, word_t *words, unsigned *word_count,
                        word_tag_t *type_tag, trap_t *trap)
{
    return read_stack_value(cpu, stack_top_address(cpu), words, word_count, type_tag, trap);
}

bool cpu_pop_value(cpu_t *cpu, word_t *words, unsigned *word_count,
                   word_tag_t *type_tag, trap_t *trap)
{
    if (!cpu_read_top_value(cpu, words, word_count, type_tag, trap)) {
        return false;
    }
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + *word_count);
    return true;
}

bool cpu_drop_value(cpu_t *cpu, trap_t *trap)
{
    tagged_word_t top_word;
    unsigned value_size;
    if (!read_value_header(cpu, stack_top_address(cpu), &top_word, &value_size, trap)) {
        return false;
    }
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + value_size);
    return true;
}

bool cpu_swap_top_values(cpu_t *cpu, trap_t *trap)
{
    word_t top_value[MAXIMUM_STACK_VALUE_WORDS];
    word_t second_value[MAXIMUM_STACK_VALUE_WORDS];
    unsigned top_size;
    unsigned second_size;
    word_tag_t top_tag;
    word_tag_t second_tag;

    /* The second item starts just below the top item (at a higher address). */
    virtual_address_t top = stack_top_address(cpu);
    if (!read_stack_value(cpu, top, top_value, &top_size, &top_tag, trap)) {
        return false;
    }
    virtual_address_t second = value_word_address(top, top_size, WRAP_AT_16_BITS);
    if (!read_stack_value(cpu, second, second_value, &second_size, &second_tag, trap)) {
        return false;
    }

    /* All or nothing: check the whole area both values occupy before writing either. */
    write_plan_t plan;
    if (!plan_write(cpu, top, WRAP_AT_16_BITS, top_size + second_size, &plan, trap)) {
        return false;
    }

    /* The old second item goes on top; the old top item goes right below it. */
    if (!write_through_plan(cpu, &plan, 0, second_value, second_size, second_tag, trap)) {
        return false;
    }
    return write_through_plan(cpu, &plan, second_size, top_value, top_size, top_tag, trap);
}

bool cpu_copy_top_pair(cpu_t *cpu, trap_t *trap)
{
    word_t top_value[MAXIMUM_STACK_VALUE_WORDS];
    word_t second_value[MAXIMUM_STACK_VALUE_WORDS];
    unsigned top_size;
    unsigned second_size;
    word_tag_t top_tag;
    word_tag_t second_tag;

    virtual_address_t top = stack_top_address(cpu);
    if (!read_stack_value(cpu, top, top_value, &top_size, &top_tag, trap)) {
        return false;
    }
    virtual_address_t second = value_word_address(top, top_size, WRAP_AT_16_BITS);
    if (!read_stack_value(cpu, second, second_value, &second_size, &second_tag, trap)) {
        return false;
    }

    /* The copies go just above the originals: the copy of the top item at the
       new SP, the copy of the second item right below it. */
    word_t new_stack_pointer = (word_t)(cpu->stack_pointer - top_size - second_size);
    virtual_address_t new_top = selector_address(cpu->stack_selector, new_stack_pointer);

    /* All or nothing: check the whole area before writing either copy. */
    write_plan_t plan;
    if (!plan_write(cpu, new_top, WRAP_AT_16_BITS, top_size + second_size, &plan, trap)) {
        return false;
    }
    if (!write_through_plan(cpu, &plan, top_size, second_value, second_size, second_tag, trap)) {
        return false;
    }
    if (!write_through_plan(cpu, &plan, 0, top_value, top_size, top_tag, trap)) {
        return false;
    }
    cpu->stack_pointer = new_stack_pointer;
    return true;
}

bool cpu_compare_and_swap_memory(cpu_t *cpu, virtual_address_t address,
                                 tagged_word_t expected, tagged_word_t desired,
                                 tagged_word_t *previous_value, bool *swapped, trap_t *trap)
{
    physical_address_t physical_address;
    trap_reason_t reason = mmu_translate(cpu, address, ACCESS_WRITE, &physical_address);
    if (reason == TRAP_NONE) {
        memory_status_t status = physical_compare_and_swap(physical_address, expected, desired,
                                                           previous_value, swapped);
        reason = trap_for_memory_status(status);
    }
    if (reason != TRAP_NONE) {
        fill_in_trap(cpu, trap, reason, address);
        return false;
    }
    return true;
}

/* ---- Run state and names ------------------------------------------------------ */

cpu_run_state_t cpu_get_run_state(cpu_t *cpu)
{
    return (cpu_run_state_t)atomic_load(&cpu->run_state);
}

void cpu_set_run_state(cpu_t *cpu, cpu_run_state_t state)
{
    atomic_store(&cpu->run_state, (int)state);
}

const char *cpu_run_state_name(cpu_run_state_t state)
{
    switch (state) {
    case CPU_STOPPED: return "stopped";
    case CPU_RUNNING: return "running";
    case CPU_HALTED:  return "halted";
    }
    return "unknown";
}

const char *trap_reason_name(trap_reason_t reason)
{
    switch (reason) {
    case TRAP_NONE:                   return "no trap";
    case TRAP_BUS_ERROR:              return "bus error";
    case TRAP_DIRECTORY_NOT_PRESENT:  return "page directory entry not present";
    case TRAP_PAGE_NOT_PRESENT:       return "page not present";
    case TRAP_SUPERVISOR_ONLY:        return "supervisor-only page";
    case TRAP_READ_ONLY:              return "write to read-only page";
    case TRAP_NO_EXECUTE:             return "execute from no-execute page";
    case TRAP_ILLEGAL_INSTRUCTION:    return "illegal instruction";
    case TRAP_PRIVILEGED_INSTRUCTION: return "privileged instruction";
    case TRAP_TYPE_ERROR:             return "type error";
    case TRAP_CALL_GATE_NOT_PRESENT:  return "call gate not present or not callable";
    case TRAP_FLOATING_POINT:         return "floating-point exception";
    case TRAP_DIVIDE_BY_ZERO:         return "divide by zero";
    case TRAP_INVALID_DECIMAL:        return "invalid decimal digit or sign";
    case TRAP_SLICE_BOUNDS:           return "slice length out of range";
    }
    return "unknown trap";
}

void format_code_address(code_address_t address, char *buffer, size_t buffer_size)
{
    uint32_t word_address = (address >> 1) & VIRTUAL_ADDRESS_MASK;
    snprintf(buffer, buffer_size, "%02X:%04X.%u",
             word_address >> 16, word_address & 0xFFFFu, address & 1u);
}
