/*
 * isa.c - The instruction set.
 *
 * Every instruction starts with a one-syllable opcode. Operands that follow
 * it are fetched with cpu_fetch_syllable(). An inline constant is a sequence
 * of 16-bit words, least significant word first; each word is two
 * syllables, high byte first. Constants start at the next syllable, with no
 * alignment padding.
 *
 * Defined so far:
 *   00     HLT     halt this CPU (privileged)
 *   01-07  ST      pop a value and store it (addressing mode = low 3 bits)
 *   08-3F  LD      typed load: 00mmmttt, mode mmm 1-7, type ttt 0-6 (5 character slice, 6 BCD slice)
 *   40     RET     return: SP = FP, then pop the activation or interrupt record there
 *   41     RETDL   RET, then remove imm8 + 1 more words (the arguments)
 *   42     CALLS   call the procedure whose address is popped off the stack
 *   43     JMP     jump to the address popped off the stack
 *   48     LDA     push the address SSEL:(SP + disp), as a far pointer
 *   49-4F  LDA     push the address an ST-format operand names, as a far pointer
 *   50     BR      branch (relative, displacement in syllables)
 *   52-5D  Bcc     conditional branches: BEQL BNEQ BLSS BGEQ BLEQ BGTR BLSSU
 *                  BGEQU BLEQU BGTRU BVS BVC (51 is reserved)
 *   5E     SOBGTR  subtract 1 from the counter at FP + dispA, branch dispB if > 0
 *   5F     AOBLEQ  add 1 to the counter at FP + dispA, branch dispB if <= 0
 *   60     MKCS    pop a length and a pointer, push a character string slice
 *   61     MKPS    pop a length and a pointer, push a signed packed BCD slice
 *   62     MOVC    copy the string or BCD number one slice points to over another's
 *   63     MOVCL   MOVC of as much as fits; BCD digits are left-aligned
 *   64     MOVCLP  pop a padding character or digit, then MOVCL and pad the rest
 *   65     MOVCR   MOVCL, but right-aligned
 *   66     MOVCRP  pop a padding character or digit, then MOVCR and pad the rest
 *   67     FILL    pop a character or digit and fill the string or BCD number with it
 *   68     GETC    push the first character or digit, and move the slice past it; Z if it was the last
 *   69     PUTC    pop a character or digit, write it over the first, and move the slice past it; Z if
 *                  it was the last
 *   6A     TAKE    pop a length and cut the slice below to it
 *   6B     DROP    pop a length and remove that much from the start of the slice below
 *   6C     SCAN    pop a word or double word and move the string slice below to the first character that
 *                  is one of its bytes, or to its end, with Z set, if there is none
 *   6D     SEEK    SCAN for the first character that is not one of the bytes
 *   80     CPY     push a copy of the top stack item
 *   81     DLT     delete the top stack item
 *   82     INC     add 1 to the top item
 *   83     DEC     subtract 1 from the top item
 *   84     COM     one's complement of the top item (float: negate, subtract 1)
 *   85     NEG     negate the top item
 *   86     TST     pop a number and set N if negative, Z if zero
 *   87     CPYP    push copies of the top two stack items, keeping their order
 *   88     DLTP    delete the top two stack items
 *   89     SWP     swap the two top stack items
 *   8A     ADD     pop the top item and add it to the next one down; strings: append (MOVCL, and move the
 *                  destination slice past what was copied)
 *   8B     SUB     pop the top item and subtract it from the next one down
 *   8C     AND     pop the top item and AND it into the next one down
 *   8D     OR      pop the top item and OR it into the next one down
 *   8E     XOR     pop the top item and XOR it into the next one down
 *   8F     CMP     like SUB, but keep only the flags: both operands are popped
 *   90     MUL     pop the top item and multiply the next one down by it
 *   91     FMAD    multiply the top two items and add the product to the third
 *   92     DIV     pop the top item and divide the next one down by it
 *   93     RMD     pop the top item; the next one down becomes its remainder by it
 *   94     ASHL    pop a shift amount and shift the next item down arithmetically
 *   95     LSHL    pop a shift amount and shift the next item down logically
 *   96     ROTL    pop a rotate amount and rotate the next item down
 *   97     ROTLC   pop a rotate amount and rotate the next item down through C
 *   98     POPMC   pop a word into MCR
 *   99     PSHMC   push MCR as a word
 *   9A     ORMC    pop a word and OR it into MCR
 *   9B     ANDMC   pop a word and AND it into MCR
 *   9C-9F work on all of PSW but CB, or in user mode on N, Z, V and C only:
 *   9C     POPSW   pop a word into PSW
 *   9D     PSHSW   push PSW as a word
 *   9E     ORSW    pop a word and OR it into PSW
 *   9F     ANDSW   pop a word and AND it into PSW
 *   A0     ADDS    pop a signed word count and add it to SP
 *   A1     ADDSD   add a displacement (as in ST, in words) to SP
 *   A2     POPX    pop a word into IX, or a far pointer into ISEL:IX
 *   A3     POPXS   pop a word into ISEL
 *   A4     PSHX    push IX as a word
 *   A5     PSHXL   push ISEL:IX as a far pointer
 *   A6     PSHXS   push ISEL as a word
 *   A7     FLSHPG  pop a pointer and invalidate the TLB entry for its page (privileged)
 *   A8     POPPD   pop a word into PDR (privileged)
 *   A9     POPCGT  pop a word into CGTR (privileged)
 *   AA     POPISP  pop a word into ISP, or a far pointer into ISSEL:ISP (privileged)
 *   AB     POPISPS pop a word into ISSEL (privileged)
 *   AC     PSHPD   push PDR as a word (privileged)
 *   AD     PSHCGT  push CGTR as a word (privileged)
 *   AE     PSHISPL push ISSEL:ISP as a far pointer (privileged)
 *   AF     PSHISPS push ISSEL as a word (privileged)
 *   C0     LDCW    push an inline word constant             tag word
 *   C1     LDCL    push an inline double word constant      tag double word
 *   C2     LDCSF   push an inline IEEE binary32 constant    tag float32
 *   C3     LDCDF   push an inline IEEE binary64 constant    tag float64
 *   C4     LDCEF   push an inline 80-bit extended constant  tag float80 (x87 layout)
 *   C5     SPLTR   split the record on top into its 3 or 6 separate words
 *   C6     MKR     make an activation record of the top 3 words
 *   C7     MKIR    make an interrupt record of the top 6 words (privileged)
 *   C8     CVTW    convert the top item to a signed word (V if it doesn't fit)
 *   C9     CVTWU   convert the top item to an unsigned word (C if it doesn't fit)
 *   CA     CVTL    convert the top item to a signed double word (V if it doesn't fit)
 *   CB     CVTLU   convert the top item to an unsigned double word (C if it doesn't fit)
 *   CC     CVTSF   convert the top item to float32
 *   CD     CVTDF   convert the top item to float64
 *   CE     CVTEF   convert the top item to float80
 *   CF     CVTD    pop an integer and store it where the BCD slice below points
 *   D0-D4  LDZ     push a zero of the type in the low 3 bits: LDZW LDZL LDZSF
 *                  LDZDF LDZEF (D5-D7 reserved)
 *   E0     NOP     do nothing
 *   F0-FF  CALLF   far call through the call gate table (imm12)
 * Every other opcode is an illegal instruction.
 *
 * Traps are precise: when an instruction traps, the code address goes back
 * to its first syllable, so the instruction can be restarted (for example
 * after the stack has been grown). Trap n enters its handler like CALLF
 * 2048 + n, and a hardware interrupt with vector v enters gate 2048 + v,
 * both on the interrupt stack; see isa_take_trap() and isa_take_interrupt()
 * below.
 */
#include "isa.h"

#include <stdio.h>

#include "activation.h"
#include "characters.h"
#include "decimal.h"
#include "floats.h"
#include "interrupt.h"
#include "machine.h"
#include "mmu.h"

#define OPCODE_COUNT 256

#define OPCODE_HLT   0x00
#define OPCODE_NOP   0xE0
#define OPCODE_RET   0x40
#define OPCODE_RETDL 0x41
#define OPCODE_CALLS 0x42
#define OPCODE_JMP   0x43
#define OPCODE_MKCS  0x60
#define OPCODE_MKPS  0x61
#define OPCODE_MOVC  0x62
#define OPCODE_MOVCL 0x63
#define OPCODE_MOVCLP 0x64
#define OPCODE_MOVCR 0x65
#define OPCODE_MOVCRP 0x66
#define OPCODE_FILL  0x67
#define OPCODE_GETC  0x68
#define OPCODE_PUTC  0x69
#define OPCODE_TAKE  0x6A
#define OPCODE_DROP  0x6B
#define OPCODE_SCAN  0x6C
#define OPCODE_SEEK  0x6D
#define OPCODE_CPY   0x80
#define OPCODE_DLT   0x81
#define OPCODE_INC   0x82
#define OPCODE_DEC   0x83
#define OPCODE_COM   0x84
#define OPCODE_NEG   0x85
#define OPCODE_TST   0x86
#define OPCODE_CPYP  0x87
#define OPCODE_DLTP  0x88
#define OPCODE_SWP   0x89
#define OPCODE_ADD   0x8A
#define OPCODE_SUB   0x8B
#define OPCODE_AND   0x8C
#define OPCODE_OR    0x8D
#define OPCODE_XOR   0x8E
#define OPCODE_CMP   0x8F
#define OPCODE_MUL   0x90
#define OPCODE_FMAD  0x91
#define OPCODE_DIV   0x92
#define OPCODE_RMD   0x93
#define OPCODE_ASHL  0x94
#define OPCODE_LSHL  0x95
#define OPCODE_ROTL  0x96
#define OPCODE_ROTLC 0x97
#define OPCODE_POPMC   0x98
#define OPCODE_PSHMC   0x99
#define OPCODE_ORMC    0x9A
#define OPCODE_ANDMC   0x9B
#define OPCODE_POPSW   0x9C
#define OPCODE_PSHSW   0x9D
#define OPCODE_ORSW    0x9E
#define OPCODE_ANDSW   0x9F
#define OPCODE_ADDS  0xA0
#define OPCODE_ADDSD 0xA1
#define OPCODE_POPX  0xA2
#define OPCODE_POPXS 0xA3
#define OPCODE_PSHX  0xA4
#define OPCODE_PSHXL 0xA5
#define OPCODE_PSHXS 0xA6
#define OPCODE_FLSHPG 0xA7
#define OPCODE_POPPD   0xA8
#define OPCODE_POPCGT  0xA9
#define OPCODE_POPISP  0xAA
#define OPCODE_POPISPS 0xAB
#define OPCODE_PSHPD   0xAC
#define OPCODE_PSHCGT  0xAD
#define OPCODE_PSHISPL 0xAE
#define OPCODE_PSHISPS 0xAF
#define OPCODE_LDCW  0xC0
#define OPCODE_LDCL  0xC1
#define OPCODE_LDCSF 0xC2
#define OPCODE_LDCDF 0xC3
#define OPCODE_LDCEF 0xC4
#define OPCODE_SPLTR 0xC5
#define OPCODE_MKR   0xC6
#define OPCODE_MKIR  0xC7
#define OPCODE_CVTW  0xC8
#define OPCODE_CVTWU 0xC9
#define OPCODE_CVTL  0xCA
#define OPCODE_CVTLU 0xCB
#define OPCODE_CVTSF 0xCC
#define OPCODE_CVTDF 0xCD
#define OPCODE_CVTEF 0xCE
#define OPCODE_CVTD  0xCF

/* Longest inline constant: an 80-bit float, 5 words. */
#define MAXIMUM_CONSTANT_WORDS MAXIMUM_STACK_VALUE_WORDS

typedef cpu_step_result_t (*instruction_handler_t)(cpu_t *cpu, uint8_t opcode);

static instruction_handler_t opcode_table[OPCODE_COUNT];

/*
 * Take a trap that the instruction itself causes. This returns STEP_CONTINUE
 * once the handler has been entered, so a helper that can fail must return a
 * bool and a trap_t for its caller to take, not a step result.
 */
static cpu_step_result_t raise_trap(cpu_t *cpu, trap_reason_t reason)
{
    trap_t trap;
    trap.reason = reason;
    trap.faulting_address = (cpu->instruction_address >> 1) & VIRTUAL_ADDRESS_MASK;
    trap.instruction_address = cpu->instruction_address;
    return isa_take_trap(cpu, trap);
}

/* Fetch one 16-bit word of an inline constant: two syllables, high byte first. */
static bool fetch_constant_word(cpu_t *cpu, word_t *word, trap_t *trap)
{
    uint8_t high_byte;
    uint8_t low_byte;
    if (!cpu_fetch_syllable(cpu, &high_byte, trap)) {
        return false;
    }
    if (!cpu_fetch_syllable(cpu, &low_byte, trap)) {
        return false;
    }
    *word = (word_t)((high_byte << 8) | low_byte);
    return true;
}

/* ---- HLT, NOP and undefined opcodes -------------------------------------- */

static cpu_step_result_t execute_illegal(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return raise_trap(cpu, TRAP_ILLEGAL_INSTRUCTION);
}

/* HLT: halt this CPU. In user mode it raises the privileged-instruction trap. */
static cpu_step_result_t execute_halt(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    if (!cpu_psw_flag(cpu, PSW_SUPERVISOR)) {
        return raise_trap(cpu, TRAP_PRIVILEGED_INSTRUCTION);
    }
    return STEP_HALTED;
}

static cpu_step_result_t execute_nop(cpu_t *cpu, uint8_t opcode)
{
    (void)cpu;
    (void)opcode;
    return STEP_CONTINUE;
}

/* Activation and interrupt records: only calls, returns, SPLTR, MKR and MKIR handle them. */
static bool is_call_record(word_tag_t tag)
{
    return tag == TAG_ACTIVATION_RECORD || tag == TAG_INTERRUPT_RECORD;
}

/* A type error that blames the instruction itself. */
static trap_t type_error_trap(cpu_t *cpu)
{
    trap_t trap;
    trap.reason = TRAP_TYPE_ERROR;
    trap.faulting_address = cpu_stack_address(cpu, 0);
    trap.instruction_address = cpu->instruction_address;
    return trap;
}

static cpu_step_result_t raise_type_error(cpu_t *cpu)
{
    return isa_take_trap(cpu, type_error_trap(cpu));
}

/* ---- Return (40) -----------------------------------------------------------
 *
 * RET first discards anything above the current frame by setting SP to FP,
 * which points at the activation record. It then pops that record and
 * returns through it: CSEL, PC, CB and FP are loaded from the record. Flags
 * are not changed.
 *
 * Through an INTERRUPT RECORD (a trap, an interrupt or a privileged call),
 * RET also restores the PSW and the old SSEL:SP, which switches back to the
 * interrupted stack and discards everything pushed since, including the
 * trap or interrupt information. RETDL then removes its imm8 + 1 words from
 * that restored stack: the arguments of a privileged call. Returning through
 * an interrupt record in user mode is a privileged-instruction trap.
 *
 * If anything other than an activation or interrupt record is at FP, that is a type
 * error, and SP, FP and the stack are left unchanged. RET does no privilege
 * check of its own: returning into a supervisor-only page in user mode
 * faults on the next instruction fetch, like any other user access to a
 * supervisor page.
 */
/*
 * Return through the activation record at FP, then remove `argument_words`
 * more words from the stack (0 for RET).
 */
static cpu_step_result_t return_through_frame(cpu_t *cpu, unsigned argument_words)
{
    word_t words[MAXIMUM_STACK_VALUE_WORDS];
    unsigned word_count;
    word_tag_t type_tag;
    trap_t trap;

    /* The record is at SSEL:FP; read it there, and move SP only once nothing can trap. */
    unsigned frame_offset = (word_t)(cpu->frame_pointer - cpu->stack_pointer);
    if (!cpu_read_stack_value(cpu, frame_offset, words, &word_count, &type_tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (type_tag == TAG_INTERRUPT_RECORD) {
        if (!cpu_psw_flag(cpu, PSW_SUPERVISOR)) {
            return raise_trap(cpu, TRAP_PRIVILEGED_INSTRUCTION);
        }
        interrupt_record_t interrupt_record = interrupt_record_from_words(words);
        cpu_set_psw(cpu, interrupt_record.program_status_word);
        cpu->stack_selector = interrupt_record.old_stack_selector;
        cpu->stack_pointer = (word_t)(interrupt_record.old_stack_pointer + argument_words);
        cpu->frame_pointer = interrupt_record.return_frame_pointer;
        cpu->code_selector = interrupt_record.return_code_selector;
        cpu->program_counter = interrupt_record.return_program_counter;
        cpu_set_psw_flag(cpu, PSW_CODE_BYTE, interrupt_record.return_code_byte);
        return STEP_CONTINUE;
    }
    if (type_tag != TAG_ACTIVATION_RECORD) {
        trap.reason = TRAP_TYPE_ERROR;
        trap.faulting_address = cpu_stack_address(cpu, frame_offset);
        trap.instruction_address = cpu->instruction_address;
        return isa_take_trap(cpu, trap);
    }

    activation_record_t record = activation_record_from_words(words);

    cpu->stack_pointer = (word_t)(cpu->frame_pointer + word_count + argument_words);
    cpu->frame_pointer = record.return_frame_pointer;
    cpu->code_selector = record.return_code_selector;
    cpu->program_counter = record.return_program_counter;
    cpu_set_psw_flag(cpu, PSW_CODE_BYTE, record.return_code_byte);
    return STEP_CONTINUE;
}

/* RET */
static cpu_step_result_t execute_return(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return return_through_frame(cpu, 0);
}

/*
 * RETDL imm8: return like RET, then remove imm8 + 1 words (1 to 256) that
 * lay below the activation record, normally the caller's arguments. They
 * are removed as raw words, whatever their tags, and are not read, so this
 * step cannot trap.
 */
static cpu_step_result_t execute_return_and_delete(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    trap_t trap;
    uint8_t operand;
    if (!cpu_fetch_syllable(cpu, &operand, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return return_through_frame(cpu, (unsigned)operand + 1);
}

/* ---- Far call (F0-FF) -------------------------------------------------------
 *
 * CALLF imm12 is two syllables: an opcode F0-FF whose low 4 bits are the top
 * of imm12, then the low 8 bits. imm12 selects an entry in the call gate
 * table, which starts at the virtual page in CGTR. Each entry is two words:
 *   word 0  PC of the procedure
 *   word 1  bits 0-5 reserved, bit 6 Present, bit 7 Callable (C),
 *           bits 8-15 CSEL of the procedure
 * CALLF may only use a gate whose C bit is set; traps and interrupts enter
 * their gates regardless. A gate that is not present, or not callable by
 * CALLF, raises trap 9 with the entry's address, so the handler can read the
 * entry to see which.
 * Entries 2048-4095 are privileged: calling through one enters supervisor
 * mode. They should be kept in read-only pages (a software convention).
 *
 * The entry is read with the caller's own rights, so user code can update
 * unprivileged entries, for example to link another code segment on the fly.
 * A page fault occurs if the entry is not paged in; "call gate not present"
 * if its Present bit is clear.
 *
 * Through an ordinary gate (0-2047), CALLF pushes an activation record
 * (return to the syllable after the CALLF, the caller's FP and CSEL), sets FP
 * to point at it, and jumps to the procedure at byte 0 of its CSEL:PC.
 *
 * Through a privileged gate (2048-4095) it enters the procedure as a trap
 * does (see enter_privileged): an interrupt record saving the whole PSW and
 * the old SSEL:SP, on the interrupt stack unless the CPU is already on it,
 * and supervisor mode. The caller's arguments stay on the caller's stack;
 * the procedure reaches them through the old SSEL:SP saved at FP+3 (a far
 * pointer) and returns with RETDL to remove them.
 *
 * Flags are not changed. On any trap nothing is changed.
 */

#define CALL_GATE_ENTRY_WORDS        2
#define CALL_GATE_FIRST_PRIVILEGED   2048
#define CALL_GATE_PRESENT            WORD_BIT(6)
#define CALL_GATE_CALLABLE           WORD_BIT(7)
#define CALL_GATE_CODE_SELECTOR_MASK 0x00FFu

/*
 * Enter a procedure: the work shared by every call. First `words_to_pop`
 * words are removed from the stack (a call target taken from the stack),
 * then an activation record is pushed that returns to the current
 * CSEL:PC/CB with the caller's FP. FP is set to point at it and execution
 * continues at procedure_selector:procedure_counter, syllable 0. Returns
 * false, with *trap filled in and nothing changed, if the record cannot be
 * pushed.
 */
static bool call_procedure(cpu_t *cpu, unsigned words_to_pop, uint8_t procedure_selector,
                           word_t procedure_counter, trap_t *trap)
{
    activation_record_t record;
    record.return_program_counter = cpu->program_counter;
    record.return_frame_pointer = cpu->frame_pointer;
    record.return_code_byte = cpu_psw_flag(cpu, PSW_CODE_BYTE);
    record.return_code_selector = cpu->code_selector;

    word_t record_words[ACTIVATION_RECORD_WORDS];
    activation_record_to_words(&record, record_words);

    /* The record replaces the popped words; write it before moving SP so a
       fault changes nothing. */
    word_t new_stack_pointer = (word_t)(cpu->stack_pointer + words_to_pop - ACTIVATION_RECORD_WORDS);
    virtual_address_t new_top = ((virtual_address_t)cpu->stack_selector << 16) | new_stack_pointer;
    if (!cpu_store_value(cpu, new_top, WRAP_AT_16_BITS, record_words, ACTIVATION_RECORD_WORDS,
                         TAG_ACTIVATION_RECORD, trap)) {
        return false;
    }

    /* Enter the procedure. Nothing below can trap. */
    cpu->stack_pointer = new_stack_pointer;
    cpu->frame_pointer = new_stack_pointer;
    cpu->code_selector = procedure_selector;
    cpu->program_counter = procedure_counter;
    cpu_set_psw_flag(cpu, PSW_CODE_BYTE, false);
    return true;
}

/*
 * Enter a privileged procedure: the work shared by traps, hardware
 * interrupts and privileged gates.
 *
 * If the CPU is not already on the interrupt stack (PSW.IST clear), the new
 * frame goes on the interrupt stack, starting at ISSEL:ISP; otherwise on the
 * current stack. First `information_words` words of trap or interrupt
 * information are pushed (tagged `information_tag`), then an interrupt
 * record returning to the current CSEL:PC/CB with the current FP, SSEL:SP
 * and PSW. FP points at the record; supervisor mode and IST are set and IP
 * is cleared; if
 * `new_priority` is not negative, it becomes the CPU's priority. Execution
 * continues at procedure_selector:procedure_counter, syllable 0.
 *
 * Returns false, with *trap filled in and the CPU unchanged, if the frame
 * cannot be pushed.
 */
static bool enter_privileged(cpu_t *cpu, uint8_t procedure_selector, word_t procedure_counter,
                             const word_t *information, unsigned information_words,
                             word_tag_t information_tag, int new_priority, trap_t *trap)
{
    bool switch_stacks = !cpu_psw_flag(cpu, PSW_INTERRUPT_STACK);
    uint8_t new_selector = switch_stacks ? cpu->interrupt_stack_selector : cpu->stack_selector;
    word_t new_top = switch_stacks ? cpu->interrupt_stack_pointer : cpu->stack_pointer;

    interrupt_record_t record;
    record.return_program_counter = cpu->program_counter;
    record.return_frame_pointer = cpu->frame_pointer;
    record.return_code_byte = cpu_psw_flag(cpu, PSW_CODE_BYTE);
    record.return_code_selector = cpu->code_selector;
    record.old_stack_pointer = cpu->stack_pointer;
    record.old_stack_selector = cpu->stack_selector;
    record.program_status_word = cpu_get_psw(cpu);
    word_t record_words[INTERRUPT_RECORD_WORDS];
    interrupt_record_to_words(&record, record_words);

    /* The information goes just below the record (at FP + 6). */
    word_t record_pointer = (word_t)(new_top - information_words - INTERRUPT_RECORD_WORDS);
    virtual_address_t record_address = ((virtual_address_t)new_selector << 16) | record_pointer;
    if (information_words > 0) {
        virtual_address_t information_address = ((virtual_address_t)new_selector << 16)
                                                | (word_t)(record_pointer + INTERRUPT_RECORD_WORDS);
        if (!cpu_store_value(cpu, information_address, WRAP_AT_16_BITS, information, information_words,
                             information_tag, trap)) {
            return false;
        }
    }
    if (!cpu_store_value(cpu, record_address, WRAP_AT_16_BITS, record_words, INTERRUPT_RECORD_WORDS,
                         TAG_INTERRUPT_RECORD, trap)) {
        return false;
    }

    /* Enter the procedure. Nothing below can trap. */
    cpu->stack_selector = new_selector;
    cpu->stack_pointer = record_pointer;
    cpu->frame_pointer = record_pointer;
    cpu->code_selector = procedure_selector;
    cpu->program_counter = procedure_counter;
    word_t psw = cpu_get_psw(cpu) | PSW_SUPERVISOR | PSW_INTERRUPT_STACK;
    psw &= (word_t)~(PSW_CODE_BYTE | PSW_IN_PROGRESS); /* IP belongs to the interrupted code */
    cpu_set_psw(cpu, psw);
    if (new_priority >= 0) {
        cpu_set_priority(cpu, new_priority);
    }
    return true;
}

/*
 * Call through gate `gate_index`: the work shared by CALLF and trap entry.
 * The activation record returns to the current CSEL:PC/CB. Returns false,
 * with *trap filled in and nothing changed, if the gate cannot be used or
 * the record cannot be pushed.
 */
/* Read call gate `gate_index`. Returns false, with *trap filled in, if it
   cannot be read, is not present, or (for CALLF) is not callable. */
static bool read_call_gate(cpu_t *cpu, unsigned gate_index, bool from_callf, uint8_t *procedure_selector,
                           word_t *procedure_counter, trap_t *trap)
{
    virtual_address_t table_address = (virtual_address_t)cpu->call_gate_table_page << PAGE_NUMBER_SHIFT;
    virtual_address_t entry_address = (table_address + gate_index * CALL_GATE_ENTRY_WORDS) & VIRTUAL_ADDRESS_MASK;
    tagged_word_t gate_counter;
    tagged_word_t gate_control;
    if (!cpu_read_memory(cpu, entry_address, ACCESS_READ, &gate_counter, trap)) {
        return false;
    }
    if (!cpu_read_memory(cpu, (entry_address + 1) & VIRTUAL_ADDRESS_MASK, ACCESS_READ, &gate_control, trap)) {
        return false;
    }
    if ((gate_control.value & CALL_GATE_PRESENT) == 0) {
        trap->reason = TRAP_CALL_GATE_NOT_PRESENT;
        trap->faulting_address = entry_address;
        trap->instruction_address = cpu->instruction_address;
        return false;
    }
    if (from_callf && (gate_control.value & CALL_GATE_CALLABLE) == 0) {
        trap->reason = TRAP_CALL_GATE_NOT_PRESENT;
        trap->faulting_address = entry_address;
        trap->instruction_address = cpu->instruction_address;
        return false;
    }

    *procedure_selector = (uint8_t)(gate_control.value & CALL_GATE_CODE_SELECTOR_MASK);
    *procedure_counter = gate_counter.value;
    return true;
}

/* CALLF through gate `gate_index`: ordinary gates call, privileged ones enter. */
static bool enter_call_gate(cpu_t *cpu, unsigned gate_index, trap_t *trap)
{
    uint8_t procedure_selector;
    word_t procedure_counter;
    if (!read_call_gate(cpu, gate_index, true, &procedure_selector, &procedure_counter, trap)) {
        return false;
    }
    if (gate_index >= CALL_GATE_FIRST_PRIVILEGED) {
        return enter_privileged(cpu, procedure_selector, procedure_counter, NULL, 0, TAG_WORD, -1, trap);
    }
    return call_procedure(cpu, 0, procedure_selector, procedure_counter, trap);
}

static cpu_step_result_t execute_call_far(cpu_t *cpu, uint8_t opcode)
{
    trap_t trap;

    uint8_t low_byte;
    if (!cpu_fetch_syllable(cpu, &low_byte, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    unsigned gate_index = ((opcode & 0x0Fu) << 8) | low_byte;

    if (!enter_call_gate(cpu, gate_index, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* ---- Stack operations (80, 81, 87-89) -------------------------------------
 *
 * These work on whole values: each item's tag gives its type and size.
 * None of them changes the flags. A reserved or invalid tag on an item they
 * read is a type error. So is an activation or interrupt record: SPLTR turns
 * one into words that these can handle.
 */

/* CPY: push a copy of the top item, with the same type. */
static cpu_step_result_t execute_copy(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    word_t value[MAXIMUM_STACK_VALUE_WORDS];
    unsigned word_count;
    word_tag_t type_tag;
    trap_t trap;

    if (!cpu_read_top_value(cpu, value, &word_count, &type_tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (is_call_record(type_tag)) {
        return raise_type_error(cpu);
    }
    if (!cpu_push_value(cpu, value, word_count, type_tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* CPYP: push copies of the top two items, keeping their order. */
static cpu_step_result_t execute_copy_pair(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    word_tag_t top_tag;
    word_tag_t second_tag;
    unsigned top_size;
    unsigned second_size;
    trap_t trap;

    if (!cpu_stack_value_type(cpu, 0, &top_tag, &top_size, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!cpu_stack_value_type(cpu, top_size, &second_tag, &second_size, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (is_call_record(top_tag) || is_call_record(second_tag)) {
        return raise_type_error(cpu);
    }
    if (!cpu_copy_top_pair(cpu, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* DLT: remove the top item. */
static cpu_step_result_t execute_delete(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    word_tag_t type_tag;
    unsigned word_count;
    trap_t trap;

    if (!cpu_stack_value_type(cpu, 0, &type_tag, &word_count, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (is_call_record(type_tag)) {
        return raise_type_error(cpu);
    }
    if (!cpu_drop_value(cpu, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* DLTP: remove the top two items, or neither if anything traps. */
static cpu_step_result_t execute_delete_pair(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    word_tag_t top_tag;
    word_tag_t second_tag;
    unsigned top_size;
    unsigned second_size;
    trap_t trap;

    if (!cpu_stack_value_type(cpu, 0, &top_tag, &top_size, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!cpu_stack_value_type(cpu, top_size, &second_tag, &second_size, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (is_call_record(top_tag) || is_call_record(second_tag)) {
        return raise_type_error(cpu);
    }
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + top_size + second_size);
    return STEP_CONTINUE;
}

/* SWP: exchange the top two items. */
static cpu_step_result_t execute_swap(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    word_tag_t top_tag;
    word_tag_t second_tag;
    unsigned top_size;
    unsigned second_size;
    trap_t trap;

    if (!cpu_stack_value_type(cpu, 0, &top_tag, &top_size, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!cpu_stack_value_type(cpu, top_size, &second_tag, &second_size, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (is_call_record(top_tag) || is_call_record(second_tag)) {
        return raise_type_error(cpu);
    }
    if (!cpu_swap_top_values(cpu, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* ---- Arithmetic and logic (82-86, 8A-97) ----------------------------------
 *
 * Two-operand instructions (ADD, SUB, AND, OR, XOR, CMP); the one-operand
 * ones (INC, DEC, COM, NEG, TST) are further down.
 *
 * The popped top item is the source and the next item down is the
 * destination. The result replaces the destination and keeps its type; SP
 * moves up past the source. If anything traps, including a type error, the
 * stack is left unchanged.
 *
 * Integer operands (word, double word) work at the destination's width. A
 * word source with a double word destination is sign-extended; a double
 * word source with a word destination is narrowing, so a type error. Mixing
 * integers and floats is a type error. Floats: see float_arithmetic_instruction().
 * Two BCD slices: see decimal_arithmetic_instruction(). Two character
 * slices: CMP, see character_compare_instruction(), and ADD, which appends
 * the source, see character_move_instruction(). With IP set, CMP and ADD take
 * nothing but an interrupted instruction on those to resume.
 *
 * SUB subtracts the source from the destination. For integers, C is set
 * when there is no borrow (the destination is at least the source, as
 * unsigned numbers) and V on signed overflow of the true difference. For
 * floats, the source's sign is flipped and the result is added.
 *
 * AND, OR and XOR are bitwise and take integers only (a float is a type
 * error), with the same width rules as ADD. N and Z come from the result; V
 * and C are cleared.
 *
 * CMP compares the destination with the source and pops both, keeping only
 * the flags. Integers: the flags are exactly SUB's. Floats: an IEEE
 * comparison, not a subtraction: N if destination < source, Z if equal
 * (+0 = -0), V if unordered (a NaN), C cleared. Only a signalling NaN raises
 * an exception (invalid), which traps if unmasked.
 */

typedef enum {
    OPERATION_ADD,
    OPERATION_SUBTRACT,
    OPERATION_COMPARE,  /* subtract, keep only the flags */
    OPERATION_AND,
    OPERATION_OR,
    OPERATION_XOR,
    OPERATION_MULTIPLY,
    OPERATION_DIVIDE,
    OPERATION_REMAINDER,
} two_operand_operation_t;

typedef struct {
    word_t words[MAXIMUM_STACK_VALUE_WORDS];
    unsigned word_count;
    word_tag_t tag;
} stack_value_t;

static bool is_integer_type(word_tag_t tag)
{
    return tag == TAG_WORD || tag == TAG_DOUBLE_WORD;
}

static bool is_float_type(word_tag_t tag)
{
    return tag == TAG_FLOAT_32 || tag == TAG_FLOAT_64 || tag == TAG_FLOAT_80;
}

/* The address a near pointer (word, relative to ISEL) or far pointer (double word) names. */
static virtual_address_t pointer_address(cpu_t *cpu, const stack_value_t *pointer)
{
    if (pointer->word_count == 1) {
        return ((virtual_address_t)cpu->index_selector << 16) | pointer->words[0];
    }
    return join_words(pointer->words[0], pointer->words[1]) & VIRTUAL_ADDRESS_MASK;
}

/* Read the source (top item) and the destination (the item below it). */
static bool read_two_operands(cpu_t *cpu, stack_value_t *source, stack_value_t *destination, trap_t *trap)
{
    if (!cpu_read_stack_value(cpu, 0, source->words, &source->word_count, &source->tag, trap)) {
        return false;
    }
    return cpu_read_stack_value(cpu, source->word_count, destination->words,
                                &destination->word_count, &destination->tag, trap);
}

/*
 * Write a result over the operand that starts `words_to_pop` words above SP,
 * then pop the words before it (none for a one-operand instruction). The
 * store comes first so that a fault leaves the stack unchanged.
 */
static bool pop_and_store_result(cpu_t *cpu, unsigned words_to_pop, const stack_value_t *result, trap_t *trap)
{
    virtual_address_t result_address = cpu_stack_address(cpu, words_to_pop);
    if (!cpu_store_value(cpu, result_address, WRAP_AT_16_BITS, result->words,
                         result->word_count, result->tag, trap)) {
        return false;
    }
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + words_to_pop);
    return true;
}

static uint32_t integer_value_of(const stack_value_t *value)
{
    if (value->word_count == 1) {
        return value->words[0];
    }
    return join_words(value->words[0], value->words[1]);
}

/* The integer value of `value` widened to `bit_count` bits by sign extension. */
static uint32_t sign_extend_to(const stack_value_t *value, unsigned bit_count)
{
    uint32_t number = integer_value_of(value);
    if (value->word_count == 1 && bit_count == 32 && (number & 0x8000u) != 0) {
        number |= 0xFFFF0000u;
    }
    return number;
}

static void set_arithmetic_flags(cpu_t *cpu, bool negative, bool zero, bool overflow, bool carry)
{
    word_t psw = cpu_get_psw(cpu);
    psw &= (word_t)~(PSW_NEGATIVE | PSW_ZERO | PSW_OVERFLOW | PSW_CARRY);
    if (negative) {
        psw |= PSW_NEGATIVE;
    }
    if (zero) {
        psw |= PSW_ZERO;
    }
    if (overflow) {
        psw |= PSW_OVERFLOW;
    }
    if (carry) {
        psw |= PSW_CARRY;
    }
    cpu_set_psw(cpu, psw);
}

typedef struct {
    uint32_t number;
    bool negative;
    bool zero;
    bool overflow;
    bool carry;
} integer_result_t;

/* A result whose V and C are clear. */
static integer_result_t make_integer_result(uint32_t number, unsigned bit_count)
{
    integer_result_t result;
    result.number = number;
    result.negative = ((number >> (bit_count - 1)) & 1u) != 0;
    result.zero = number == 0;
    result.overflow = false;
    result.carry = false;
    return result;
}

static uint32_t width_mask_for(unsigned bit_count)
{
    return bit_count == 32 ? 0xFFFFFFFFu : 0xFFFFu;
}

/* A number of the given width (16 or 32 bits) read as signed. */
static int64_t sign_extend_number(uint32_t number, unsigned bit_count)
{
    uint32_t sign_bit = 1u << (bit_count - 1);
    if ((number & sign_bit) != 0) {
        return (int64_t)number - ((int64_t)1 << bit_count);
    }
    return (int64_t)number;
}

/* first + second + carry_in at the given width (16 or 32 bits), with all flags. */
static integer_result_t add_integers(uint32_t first, uint32_t second, unsigned carry_in, unsigned bit_count)
{
    uint64_t full_sum = (uint64_t)first + second + carry_in;
    integer_result_t result = make_integer_result((uint32_t)full_sum & width_mask_for(bit_count), bit_count);
    result.carry = (full_sum >> bit_count) != 0;

    /* Signed overflow: both addends have the same sign and the result's sign differs. */
    uint32_t sign_bit = 1u << (bit_count - 1);
    bool addends_same_sign = (first & sign_bit) == (second & sign_bit);
    result.overflow = addends_same_sign && (result.number & sign_bit) != (first & sign_bit);
    return result;
}

/*
 * first - second, done as first + (NOT second) + 1. The carry out of that
 * addition is "no borrow". Doing it this way, rather than adding the negated
 * second operand, keeps C and V right when it is 0 or the most negative value.
 */
static integer_result_t subtract_integers(uint32_t first, uint32_t second, unsigned bit_count)
{
    return add_integers(first, ~second & width_mask_for(bit_count), 1, bit_count);
}

/* Store an integer result (see pop_and_store_result) and set the flags from it. */
static cpu_step_result_t finish_integer_result(cpu_t *cpu, unsigned words_to_pop, const stack_value_t *operand,
                                               const integer_result_t *integer_result)
{
    stack_value_t result;
    result.tag = operand->tag;
    result.word_count = operand->word_count;
    result.words[0] = low_word_of(integer_result->number);
    result.words[1] = high_word_of(integer_result->number);

    trap_t trap;
    if (!pop_and_store_result(cpu, words_to_pop, &result, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    set_arithmetic_flags(cpu, integer_result->negative, integer_result->zero,
                         integer_result->overflow, integer_result->carry);
    return STEP_CONTINUE;
}

/*
 * first * second at the given width (16 or 32 bits), keeping the low half of
 * the product. V: the signed product does not fit. C: the unsigned product
 * does not fit (both operands read as unsigned numbers of that width).
 */
static integer_result_t multiply_integers(uint32_t first, uint32_t second, unsigned bit_count)
{
    uint32_t width_mask = width_mask_for(bit_count);
    uint64_t unsigned_product = (uint64_t)first * second;
    integer_result_t result = make_integer_result((uint32_t)unsigned_product & width_mask, bit_count);
    result.carry = (unsigned_product >> bit_count) != 0;

    int64_t signed_first = sign_extend_number(first, bit_count);
    int64_t signed_second = sign_extend_number(second, bit_count);
    int64_t signed_product = signed_first * signed_second;
    result.overflow = signed_product != sign_extend_number(result.number, bit_count);
    return result;
}

/*
 * Signed division, the quotient truncated toward zero, so the remainder has
 * the dividend's sign (or is zero). The divisor is not zero. The only
 * overflow is the most negative number divided by -1: the quotient wraps to
 * the most negative number with V set, and the remainder is 0. C is cleared.
 */
static integer_result_t divide_integers(uint32_t dividend, uint32_t divisor, unsigned bit_count, bool want_remainder)
{
    int64_t signed_dividend = sign_extend_number(dividend, bit_count);
    int64_t signed_divisor = sign_extend_number(divisor, bit_count);
    int64_t quotient = signed_dividend / signed_divisor;  /* C also truncates toward zero */
    int64_t remainder = signed_dividend % signed_divisor;

    int64_t answer = want_remainder ? remainder : quotient;
    integer_result_t result = make_integer_result((uint32_t)answer & width_mask_for(bit_count), bit_count);
    if (!want_remainder) {
        result.overflow = quotient != sign_extend_number(result.number, bit_count);
    }
    return result;
}

/* The trap for an integer or BCD DIV or RMD by zero, reporting the divisor's address. */
static cpu_step_result_t raise_divide_by_zero(cpu_t *cpu)
{
    trap_t trap;
    trap.reason = TRAP_DIVIDE_BY_ZERO;
    trap.faulting_address = cpu_stack_address(cpu, 0);
    trap.instruction_address = cpu->instruction_address;
    return isa_take_trap(cpu, trap);
}

static cpu_step_result_t integer_arithmetic_instruction(cpu_t *cpu, two_operand_operation_t operation,
                                                        const stack_value_t *source,
                                                        const stack_value_t *destination)
{
    if (source->word_count > destination->word_count) {
        return raise_type_error(cpu); /* narrowing */
    }

    unsigned bit_count = destination->word_count * 16;
    uint32_t destination_number = integer_value_of(destination);
    uint32_t source_number = sign_extend_to(source, bit_count);
    integer_result_t result = { 0 };

    bool is_division = operation == OPERATION_DIVIDE || operation == OPERATION_REMAINDER;
    if (is_division && source_number == 0) {
        return raise_divide_by_zero(cpu);
    }

    switch (operation) {
    case OPERATION_ADD:
        result = add_integers(destination_number, source_number, 0, bit_count);
        break;
    case OPERATION_SUBTRACT:
    case OPERATION_COMPARE:
        result = subtract_integers(destination_number, source_number, bit_count);
        break;
    case OPERATION_AND:
        result = make_integer_result(destination_number & source_number, bit_count);
        break;
    case OPERATION_OR:
        result = make_integer_result(destination_number | source_number, bit_count);
        break;
    case OPERATION_XOR:
        result = make_integer_result(destination_number ^ source_number, bit_count);
        break;
    case OPERATION_MULTIPLY:
        result = multiply_integers(destination_number, source_number, bit_count);
        break;
    case OPERATION_DIVIDE:
        result = divide_integers(destination_number, source_number, bit_count, false);
        break;
    case OPERATION_REMAINDER:
        result = divide_integers(destination_number, source_number, bit_count, true);
        break;
    }

    if (operation == OPERATION_COMPARE) {
        /* Keep only the flags: pop both operands. Nothing is written, so nothing can trap. */
        cpu->stack_pointer = (word_t)(cpu->stack_pointer + source->word_count + destination->word_count);
        set_arithmetic_flags(cpu, result.negative, result.zero, result.overflow, result.carry);
        return STEP_CONTINUE;
    }
    return finish_integer_result(cpu, source->word_count, destination, &result);
}

/*
 * Finish a float operation begun with float_operation_begin(): record its
 * exceptions in MCR, take the floating-point trap if one is unmasked (before
 * anything is written), otherwise store the result (see
 * pop_and_store_result) and set N and Z from it, clearing V and C.
 */
static cpu_step_result_t finish_float_result(cpu_t *cpu, unsigned words_to_pop, const stack_value_t *result)
{
    trap_t trap;
    bool trap_needed;
    cpu->math_control = float_operation_end(cpu->math_control, &trap_needed);
    if (trap_needed) {
        trap.reason = TRAP_FLOATING_POINT;
        trap.faulting_address = cpu_stack_address(cpu, words_to_pop);
        trap.instruction_address = cpu->instruction_address;
        return isa_take_trap(cpu, trap);
    }

    if (!pop_and_store_result(cpu, words_to_pop, result, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    bool negative;
    bool zero;
    float_classify(result->tag, result->words, &negative, &zero);
    set_arithmetic_flags(cpu, negative, zero, false, false);
    return STEP_CONTINUE;
}

/*
 * Float arithmetic. A smaller float source is promoted to the destination's
 * type; a larger one would be narrowing, so a type error. The result is
 * rounded as MCR says. Any exception raised is recorded in MCR; if one is
 * unmasked, the floating-point exception trap is taken before anything is
 * written, so the stack is unchanged. Otherwise N and Z come from the result
 * and V and C are cleared.
 */
static cpu_step_result_t float_arithmetic_instruction(cpu_t *cpu, two_operand_operation_t operation,
                                                      const stack_value_t *source,
                                                      const stack_value_t *destination)
{
    if (source->word_count > destination->word_count) {
        return raise_type_error(cpu); /* narrowing */
    }

    stack_value_t result;
    result.tag = destination->tag;
    result.word_count = destination->word_count;

    float_operation_begin(cpu->math_control);
    word_t promoted_source[MAXIMUM_STACK_VALUE_WORDS];
    float_promote(source->tag, source->words, destination->tag, promoted_source);
    if (operation == OPERATION_SUBTRACT) {
        float_negate(destination->tag, promoted_source);
    }
    float_operation_t float_operation = FLOAT_ADD;
    if (operation == OPERATION_MULTIPLY) {
        float_operation = FLOAT_MULTIPLY;
    } else if (operation == OPERATION_DIVIDE) {
        float_operation = FLOAT_DIVIDE;
    } else if (operation == OPERATION_REMAINDER) {
        float_operation = FLOAT_REMAINDER;
    }
    float_arithmetic(float_operation, destination->tag, destination->words, promoted_source, result.words);
    return finish_float_result(cpu, source->word_count, &result);
}

/* Float CMP: see the comment at the top of this section. */
static cpu_step_result_t float_compare_instruction(cpu_t *cpu, const stack_value_t *source,
                                                   const stack_value_t *destination)
{
    if (source->word_count > destination->word_count) {
        return raise_type_error(cpu); /* narrowing */
    }

    float_operation_begin(cpu->math_control);
    word_t promoted_source[MAXIMUM_STACK_VALUE_WORDS];
    float_promote(source->tag, source->words, destination->tag, promoted_source);
    bool less;
    bool equal;
    bool greater;
    bool unordered;
    float_compare(destination->tag, destination->words, promoted_source, &less, &equal, &greater, &unordered);
    bool trap_needed;
    cpu->math_control = float_operation_end(cpu->math_control, &trap_needed);

    if (trap_needed) {
        trap_t trap;
        trap.reason = TRAP_FLOATING_POINT;
        trap.faulting_address = cpu_stack_address(cpu, source->word_count);
        trap.instruction_address = cpu->instruction_address;
        return isa_take_trap(cpu, trap);
    }

    cpu->stack_pointer = (word_t)(cpu->stack_pointer + source->word_count + destination->word_count);
    set_arithmetic_flags(cpu, less, equal, unordered, false);
    return STEP_CONTINUE;
}

/* ---- Packed BCD ----------------------------------------------------------------
 *
 * A BCD slice on the stack points to a signed decimal number in memory (see
 * decimal.h). ADD, SUB, MUL, DIV and RMD on two slices write the result over
 * the destination's number in memory and leave the destination slice on the
 * stack; CMP pops both slices and keeps only the flags.
 *
 * A result too long for the destination keeps its low digits and sets V. N
 * and Z come from the number stored, C is cleared, and a zero is always
 * stored as plus. A digit above 9 or a sign below A raises trap 12 with the
 * address of the word that holds it. On any trap nothing is changed. Both
 * numbers are read before the result is written, so they may overlap.
 */

/* Read the number a BCD slice points to. */
static bool read_decimal(cpu_t *cpu, const stack_value_t *slice_value, decimal_t *number, trap_t *trap)
{
    bcd_slice_t slice = bcd_slice_from_words(slice_value->words);
    word_t memory_words[BCD_MAXIMUM_MEMORY_WORDS];
    if (!cpu_load_words(cpu, slice.base_address, WRAP_AT_24_BITS, memory_words,
                        bcd_slice_memory_words(&slice), trap)) {
        return false;
    }

    unsigned bad_word;
    if (!decimal_unpack(&slice, memory_words, number, &bad_word)) {
        trap->reason = TRAP_INVALID_DECIMAL;
        trap->faulting_address = (slice.base_address + bad_word) & VIRTUAL_ADDRESS_MASK;
        trap->instruction_address = cpu->instruction_address;
        return false;
    }
    return true;
}

/*
 * Store a number where `slice_value` points. *number becomes the number
 * stored: the low digits that fit, a zero always plus. *overflow tells
 * whether nonzero digits were lost.
 */
static bool store_decimal(cpu_t *cpu, const stack_value_t *slice_value, decimal_t *number, bool *overflow,
                          trap_t *trap)
{
    bcd_slice_t slice = bcd_slice_from_words(slice_value->words);
    *overflow = decimal_truncate(number, slice.length);

    word_t memory_words[BCD_MAXIMUM_MEMORY_WORDS];
    word_t masks[BCD_MAXIMUM_MEMORY_WORDS];
    decimal_pack(&slice, number, memory_words, masks);
    return cpu_store_masked_words(cpu, slice.base_address, WRAP_AT_24_BITS, memory_words, masks,
                                  bcd_slice_memory_words(&slice), trap);
}

/* Store a result where `slice_value` points, pop `words_to_pop` words and set the flags. */
static cpu_step_result_t finish_decimal_result(cpu_t *cpu, unsigned words_to_pop, const stack_value_t *slice_value,
                                               decimal_t *result)
{
    bool overflow;
    trap_t trap;
    if (!store_decimal(cpu, slice_value, result, &overflow, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + words_to_pop);
    set_arithmetic_flags(cpu, result->negative, decimal_is_zero(result), overflow, false);
    return STEP_CONTINUE;
}

static cpu_step_result_t decimal_arithmetic_instruction(cpu_t *cpu, two_operand_operation_t operation,
                                                        const stack_value_t *source,
                                                        const stack_value_t *destination)
{
    decimal_t source_number;
    decimal_t destination_number;
    trap_t trap;
    if (!read_decimal(cpu, source, &source_number, &trap)
        || !read_decimal(cpu, destination, &destination_number, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    decimal_t result;
    decimal_t unused;
    switch (operation) {
    case OPERATION_ADD:
        result = decimal_add(&destination_number, &source_number);
        break;
    case OPERATION_SUBTRACT:
        source_number.negative = !source_number.negative;
        result = decimal_add(&destination_number, &source_number);
        break;
    case OPERATION_MULTIPLY:
        result = decimal_multiply(&destination_number, &source_number);
        break;
    case OPERATION_DIVIDE:
    case OPERATION_REMAINDER:
        if (decimal_is_zero(&source_number)) {
            return raise_divide_by_zero(cpu);
        }
        if (operation == OPERATION_DIVIDE) {
            decimal_divide(&destination_number, &source_number, &result, &unused);
        } else {
            decimal_divide(&destination_number, &source_number, &unused, &result);
        }
        break;
    case OPERATION_COMPARE: {
        int order = decimal_compare(&destination_number, &source_number);
        cpu->stack_pointer = (word_t)(cpu->stack_pointer + source->word_count + destination->word_count);
        set_arithmetic_flags(cpu, order < 0, order == 0, false, false);
        return STEP_CONTINUE;
    }
    default:
        return raise_type_error(cpu); /* no bitwise logic on BCD */
    }
    return finish_decimal_result(cpu, source->word_count, destination, &result);
}

/* CVTD: pop a signed integer and store it where the BCD slice below it points. */
static cpu_step_result_t execute_convert_decimal(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t source;
    stack_value_t destination;
    trap_t trap;
    if (!read_two_operands(cpu, &source, &destination, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!is_integer_type(source.tag) || destination.tag != TAG_BCD_SLICE) {
        return raise_type_error(cpu);
    }

    decimal_t result = decimal_from_integer((int32_t)sign_extend_to(&source, 32));
    return finish_decimal_result(cpu, source.word_count, &destination, &result);
}

/* ---- Making slices (60, 61) ----------------------------------------------------
 *
 * MKCS and MKPS pop a length, then a near or far pointer, and push a slice
 * starting at the first character or digit of the word it names. The length
 * is a word or double word; one out of range raises trap 13. No memory but
 * the stack is read, and flags are not changed. On any trap the stack is
 * unchanged.
 */

/* Read the operands of MKCS or MKPS. If they are not valid, returns false
   with *trap filled in, but not taken. */
static bool read_slice_operands(cpu_t *cpu, uint32_t maximum_length,
                                stack_value_t *length, stack_value_t *pointer, trap_t *trap)
{
    if (!read_two_operands(cpu, length, pointer, trap)) {
        return false;
    }
    if (!is_integer_type(length->tag) || !is_integer_type(pointer->tag)) {
        *trap = type_error_trap(cpu);
        return false;
    }
    if (integer_value_of(length) > maximum_length) { /* unsigned */
        trap->reason = TRAP_SLICE_BOUNDS;
        trap->faulting_address = cpu_stack_address(cpu, 0);
        trap->instruction_address = cpu->instruction_address;
        return false;
    }
    return true;
}

/* Replace the operands with the slice, which may be longer than they are. */
static cpu_step_result_t push_slice(cpu_t *cpu, const stack_value_t *length, const stack_value_t *pointer,
                                    const stack_value_t *slice)
{
    /* This wraps if SP must move down; so does the addition to SP, which undoes it. */
    unsigned words_to_pop = length->word_count + pointer->word_count - slice->word_count;
    trap_t trap;
    if (!pop_and_store_result(cpu, words_to_pop, slice, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* MKCS: the length is in characters, 0-65535. */
static cpu_step_result_t execute_make_character_slice(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t length;
    stack_value_t pointer;
    trap_t trap;
    if (!read_slice_operands(cpu, CHARACTER_SLICE_MAXIMUM_LENGTH, &length, &pointer, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    character_slice_t slice;
    slice.base_address = pointer_address(cpu, &pointer);
    slice.base_character = 0;
    slice.length = (word_t)integer_value_of(&length);

    stack_value_t result;
    result.tag = TAG_CHARACTER_SLICE;
    result.word_count = CHARACTER_SLICE_WORDS;
    character_slice_to_words(&slice, result.words);
    return push_slice(cpu, &length, &pointer, &result);
}

/* MKPS: the length is in digits, 0-31, not counting the sign. */
static cpu_step_result_t execute_make_bcd_slice(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t length;
    stack_value_t pointer;
    trap_t trap;
    if (!read_slice_operands(cpu, BCD_SLICE_MAXIMUM_DIGITS, &length, &pointer, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    bcd_slice_t slice;
    slice.base_address = pointer_address(cpu, &pointer);
    slice.base_digit = 0;
    slice.length = integer_value_of(&length);

    stack_value_t result;
    result.tag = TAG_BCD_SLICE;
    result.word_count = BCD_SLICE_WORDS;
    bcd_slice_to_words(&slice, result.words);
    return push_slice(cpu, &length, &pointer, &result);
}

/* ---- Long instructions ------------------------------------------------------------
 *
 * CMP, ADD, the moves (62-66), FILL (67), SCAN (6C) and SEEK (6D) of character
 * strings can run for a long time, so they can stop part way through. IP is set while one runs. A page fault or an
 * interrupt saves the number of characters done, the restart index, on the
 * stack above the operands, and leaves IP set. The instruction continues from there when
 * it is executed again. `resumed` says that this is such a run: its restart
 * index was read from the top of the stack and is still there, with the
 * operands below it. An index past the end of a string is harmless.
 */

/* How many characters are done between looks for a pending interrupt. */
#define CHARACTERS_PER_INTERRUPT_CHECK 64

/*
 * Leave a long instruction part way through: put its restart index on the
 * stack, above its operands, with IP left set. If the instruction was itself
 * resumed (`resumed`), the index it started from is still at SP and is
 * overwritten. If the index cannot be written, returns false with *trap
 * filled in, and SP and IP as they were when the instruction started.
 */
static bool save_restart_index(cpu_t *cpu, bool resumed, word_t restart_index, trap_t *trap)
{
    word_t new_stack_pointer = (word_t)(cpu->stack_pointer - (resumed ? 0 : 1));
    virtual_address_t new_top = ((virtual_address_t)cpu->stack_selector << 16) | new_stack_pointer;
    if (!cpu_store_value(cpu, new_top, WRAP_AT_16_BITS, &restart_index, 1, TAG_WORD, trap)) {
        cpu_set_psw_flag(cpu, PSW_IN_PROGRESS, resumed);
        return false;
    }
    cpu->stack_pointer = new_stack_pointer;
    return true;
}

/* Whether to stop for an interrupt, having started at `first_index` and got
   to `index`. Never on the first character, so that every run makes progress. */
static bool should_stop_for_interrupt(cpu_t *cpu, unsigned first_index, unsigned index)
{
    unsigned characters_done = index - first_index;
    return characters_done != 0 && characters_done % CHARACTERS_PER_INTERRUPT_CHECK == 0
           && interrupt_is_pending(cpu);
}

/* Save the restart index and go back to the start of the instruction:
   cpu_step() takes the interrupt before executing it again. If another CPU
   got there first, it simply resumes. */
static cpu_step_result_t stop_for_interrupt(cpu_t *cpu, bool resumed, unsigned index)
{
    trap_t trap;
    if (!save_restart_index(cpu, resumed, (word_t)index, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu_set_code_address(cpu, cpu->instruction_address);
    return STEP_CONTINUE;
}

/* Save the restart index and take the trap that stopped the instruction. If
   the index cannot be saved, that fault is taken instead. */
static cpu_step_result_t stop_for_trap(cpu_t *cpu, bool resumed, unsigned index, trap_t trap)
{
    trap_t save_trap;
    if (!save_restart_index(cpu, resumed, (word_t)index, &save_trap)) {
        return isa_take_trap(cpu, save_trap);
    }
    return isa_take_trap(cpu, trap);
}

/*
 * Read the operands of a move, comparison or fill, which start `offset` words
 * above SP: the padding, a word, if `padding` is not NULL, then the source, if
 * `source` is not NULL, and the destination. The types of the last two are not
 * checked. Returns false with *trap filled in, but not taken, on any trap.
 */
static bool read_slices(cpu_t *cpu, unsigned offset, stack_value_t *padding, stack_value_t *source,
                        stack_value_t *destination, trap_t *trap)
{
    if (padding != NULL) {
        if (!cpu_read_stack_value(cpu, offset, padding->words, &padding->word_count, &padding->tag, trap)) {
            return false;
        }
        if (padding->tag != TAG_WORD) {
            *trap = type_error_trap(cpu);
            return false;
        }
        offset += padding->word_count;
    }
    if (source != NULL) {
        if (!cpu_read_stack_value(cpu, offset, source->words, &source->word_count, &source->tag, trap)) {
            return false;
        }
        offset += source->word_count;
    }
    return cpu_read_stack_value(cpu, offset, destination->words, &destination->word_count, &destination->tag, trap);
}

/*
 * Read the operands of a long instruction executed with IP set. The top of
 * the stack must be its restart index, a word, with the operands below: the
 * padding if `padding` is not NULL, a source character slice if `source` is
 * not NULL, and a destination character slice. Anything else is a type error, which leaves the stack and IP as they are. Returns false
 * with *trap filled in, but not taken, on any trap.
 */
static bool read_interrupted_operands(cpu_t *cpu, stack_value_t *padding, stack_value_t *source,
                                      stack_value_t *destination, unsigned *first_index, trap_t *trap)
{
    stack_value_t restart_index;
    if (!cpu_read_stack_value(cpu, 0, restart_index.words, &restart_index.word_count, &restart_index.tag, trap)) {
        return false;
    }
    if (restart_index.tag != TAG_WORD) {
        *trap = type_error_trap(cpu);
        return false;
    }
    if (!read_slices(cpu, 1, padding, source, destination, trap)) {
        return false;
    }
    if ((source != NULL && source->tag != TAG_CHARACTER_SLICE) || destination->tag != TAG_CHARACTER_SLICE) {
        *trap = type_error_trap(cpu);
        return false;
    }
    *first_index = restart_index.words[0];
    return true;
}

/* ---- Character strings ---------------------------------------------------------- */

/* The word that holds character `index` of a string. */
static virtual_address_t character_word_address(const character_slice_t *slice, unsigned index)
{
    return (slice->base_address + (slice->base_character + index) / 2) & VIRTUAL_ADDRESS_MASK;
}

static bool character_is_low_byte(const character_slice_t *slice, unsigned index)
{
    return (slice->base_character + index) % 2 != 0;
}

/*
 * Read character `index` of a string. `*memory_word` keeps the word it is in
 * between calls: reading the characters in order from `first_index` reads
 * each word once.
 */
static bool read_character(cpu_t *cpu, const character_slice_t *slice, unsigned index, unsigned first_index,
                           word_t *memory_word, uint8_t *character, trap_t *trap)
{
    bool is_low_byte = character_is_low_byte(slice, index);
    if (index == first_index || !is_low_byte) {
        if (!cpu_load_words(cpu, character_word_address(slice, index), WRAP_AT_24_BITS, memory_word, 1, trap)) {
            return false;
        }
    }
    *character = (uint8_t)(is_low_byte ? *memory_word & 0xFFu : *memory_word >> 8);
    return true;
}

/* Replace character `index` of a string, leaving the other byte of its word alone. */
static bool write_character(cpu_t *cpu, const character_slice_t *slice, unsigned index, uint8_t character,
                            trap_t *trap)
{
    unsigned shift = character_is_low_byte(slice, index) ? 0 : 8;
    word_t memory_word = (word_t)(character << shift);
    word_t mask = (word_t)(0xFFu << shift);
    return cpu_store_masked_words(cpu, character_word_address(slice, index), WRAP_AT_24_BITS, &memory_word, &mask,
                                  1, trap);
}

/*
 * CMP on two character slices: the first characters that differ, compared as
 * unsigned numbers, decide; if there are none, the shorter string is less.
 * Nothing past the first difference is read. This is a long instruction.
 */
static cpu_step_result_t character_compare_instruction(cpu_t *cpu, const stack_value_t *source,
                                                       const stack_value_t *destination,
                                                       bool resumed, unsigned first_index)
{
    character_slice_t source_slice = character_slice_from_words(source->words);
    character_slice_t destination_slice = character_slice_from_words(destination->words);
    unsigned common_length = source_slice.length < destination_slice.length ? source_slice.length
                                                                            : destination_slice.length;
    bool less = destination_slice.length < source_slice.length;
    bool equal = destination_slice.length == source_slice.length;
    word_t source_word = 0;
    word_t destination_word = 0;

    cpu_set_psw_flag(cpu, PSW_IN_PROGRESS, true);

    for (unsigned index = first_index; index < common_length; index++) {
        if (should_stop_for_interrupt(cpu, first_index, index)) {
            return stop_for_interrupt(cpu, resumed, index);
        }

        uint8_t source_character;
        uint8_t destination_character;
        trap_t trap;
        if (!read_character(cpu, &source_slice, index, first_index, &source_word, &source_character, &trap)
            || !read_character(cpu, &destination_slice, index, first_index, &destination_word,
                               &destination_character, &trap)) {
            return stop_for_trap(cpu, resumed, index, trap);
        }
        if (source_character != destination_character) {
            less = destination_character < source_character;
            equal = false;
            break;
        }
    }

    unsigned words_to_pop = (resumed ? 1 : 0) + source->word_count + destination->word_count;
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + words_to_pop);
    set_arithmetic_flags(cpu, less, equal, false, false);
    cpu_set_psw_flag(cpu, PSW_IN_PROGRESS, false);
    return STEP_CONTINUE;
}

/* ---- Moving data (62-66) ---------------------------------------------------------------
 *
 * MOVC copies what the source slice (the top item) points to over what the
 * destination slice (the next item) points to, then pops the source slice.
 * The slices must be of the same type. A source longer than the destination
 * raises trap 13 with the address of the source slice. The source and
 * destination may overlap. MOVC does not change the flags.
 *
 * MOVCL is the same, except that a source longer than the destination does
 * not trap: only what fits is copied. The digits of BCD numbers are aligned
 * at the left, not the right.
 *
 * MOVCLP is MOVCL with a third operand, on top of the source slice, which it
 * also pops: a word with a character (low 8 bits) or a digit (low 4 bits) that
 * replaces the rest of the destination.
 *
 * MOVCR is MOVCL aligned at the right: the last characters or digits of the
 * source, as many as fit, go to the end of the destination. MOVCRP pads what
 * is before them, with the same operands as MOVCLP.
 *
 * These four set Z if what was copied, not counting padding, fills the
 * destination, and V if part of the source was cut off; otherwise they clear
 * them. N and C are not changed, and on a trap no flag is.
 */

typedef enum {
    MOVE_WHOLE,         /* MOVC: trap if the source does not fit */
    MOVE_LEFT_ALIGNED,  /* MOVCL, MOVCLP */
    MOVE_RIGHT_ALIGNED, /* MOVCR, MOVCRP */
    MOVE_APPEND,        /* ADD on character slices: MOVCL, then move the destination slice past the copy */
    MOVE_ONLY_PADDING,  /* FILL: the source is empty, and the flags are not changed */
} move_alignment_t;

/* The flags of MOVCL, MOVCLP, MOVCR, MOVCRP and ADD, from the lengths of the slices. */
static void set_move_flags(cpu_t *cpu, unsigned source_length, unsigned destination_length)
{
    cpu_set_psw_flag(cpu, PSW_ZERO, source_length >= destination_length);
    cpu_set_psw_flag(cpu, PSW_OVERFLOW, source_length > destination_length);
}

/* Trap 13, blaming the slice that starts `offset` words above SP. */
static cpu_step_result_t raise_slice_bounds(cpu_t *cpu, unsigned offset)
{
    trap_t trap;
    trap.reason = TRAP_SLICE_BOUNDS;
    trap.faulting_address = cpu_stack_address(cpu, offset);
    trap.instruction_address = cpu->instruction_address;
    return isa_take_trap(cpu, trap);
}

/*
 * Whether a destination of `length` characters starts inside the source, after
 * its first character. The copy must then start from the last character, so
 * as not to overwrite characters it has still to read.
 */
static bool must_move_backward(const character_slice_t *source, const character_slice_t *destination, unsigned length)
{
    uint32_t source_start = source->base_address * 2 + source->base_character;
    uint32_t destination_start = destination->base_address * 2 + destination->base_character;
    uint32_t distance = (destination_start - source_start) & (2 * VIRTUAL_ADDRESS_MASK + 1);
    return distance > 0 && distance < length;
}

/* Make a slice start `count` characters later, with the same end. */
static void skip_characters(character_slice_t *slice, unsigned count)
{
    unsigned position = slice->base_character + count;
    slice->base_address = (slice->base_address + position / 2) & VIRTUAL_ADDRESS_MASK;
    slice->base_character = position % 2;
    slice->length = (word_t)(slice->length - count);
}

/*
 * The moves on two character slices: a long instruction. Destination characters
 * that the source does not reach are left alone, or, for MOVCLP and MOVCRP
 * (`padding` is not NULL), padded. That happens after all the copying, since they may
 * overlap the source, and the restart index counts on. The direction depends
 * only on the slices, so a resumed run goes the same way.
 *
 * ADD changes the destination slice only once everything is copied. If that
 * faults, the restart index says so, and a resumed run only does that.
 */
static cpu_step_result_t character_move_instruction(cpu_t *cpu, const stack_value_t *padding,
                                                    const stack_value_t *source,
                                                    const stack_value_t *destination, move_alignment_t alignment,
                                                    bool resumed, unsigned first_index)
{
    character_slice_t source_slice = character_slice_from_words(source->words);
    character_slice_t destination_slice = character_slice_from_words(destination->words);
    unsigned source_length = source_slice.length;
    unsigned length = source_length;
    if (length > destination_slice.length) {
        if (alignment == MOVE_WHOLE) {
            return raise_slice_bounds(cpu, resumed ? 1 : 0); /* the source is below the restart index */
        }
        length = destination_slice.length;
    }
    character_slice_t whole_destination = destination_slice;
    if (alignment == MOVE_RIGHT_ALIGNED) { /* leave only the parts that are copied */
        skip_characters(&source_slice, source_slice.length - length);
        skip_characters(&destination_slice, destination_slice.length - length);
    }
    bool backward = must_move_backward(&source_slice, &destination_slice, length);
    unsigned end = padding != NULL ? whole_destination.length : length;
    unsigned first_padding_position = alignment == MOVE_RIGHT_ALIGNED ? 0 : length; /* in whole_destination */

    cpu_set_psw_flag(cpu, PSW_IN_PROGRESS, true);

    for (unsigned index = first_index; index < end; index++) {
        if (should_stop_for_interrupt(cpu, first_index, index)) {
            return stop_for_interrupt(cpu, resumed, index);
        }

        bool is_padding = index >= length;
        bool succeeded;
        trap_t trap;
        if (is_padding) {
            uint8_t character = (uint8_t)(padding->words[0] & 0xFFu);
            succeeded = write_character(cpu, &whole_destination, first_padding_position + (index - length), character,
                                        &trap);
        } else {
            unsigned position = backward ? length - 1 - index : index;
            word_t memory_word;
            uint8_t character;
            /* `position` as the first index: always read memory. */
            succeeded = read_character(cpu, &source_slice, position, position, &memory_word, &character, &trap)
                        && write_character(cpu, &destination_slice, position, character, &trap);
        }
        if (!succeeded) {
            return stop_for_trap(cpu, resumed, index, trap);
        }
    }

    unsigned words_to_pop = (resumed ? 1 : 0) + (padding != NULL ? padding->word_count : 0) + source->word_count;
    if (alignment == MOVE_APPEND) {
        character_slice_t rest = whole_destination;
        skip_characters(&rest, length);
        stack_value_t result = *destination;
        character_slice_to_words(&rest, result.words);
        trap_t trap;
        if (!pop_and_store_result(cpu, words_to_pop, &result, &trap)) {
            return stop_for_trap(cpu, resumed, length, trap);
        }
    } else {
        cpu->stack_pointer = (word_t)(cpu->stack_pointer + words_to_pop);
    }
    if (alignment != MOVE_WHOLE && alignment != MOVE_ONLY_PADDING) {
        set_move_flags(cpu, source_length, whole_destination.length);
    }
    cpu_set_psw_flag(cpu, PSW_IN_PROGRESS, false);
    return STEP_CONTINUE;
}

/*
 * MOVC on two BCD slices: the destination becomes the source's number, with
 * zeros in front. At most 9 words are written, all or nothing, so this never
 * stops part way through and does not use IP.
 */
static cpu_step_result_t decimal_move_instruction(cpu_t *cpu, const stack_value_t *source,
                                                  const stack_value_t *destination)
{
    if (bcd_slice_from_words(source->words).length > bcd_slice_from_words(destination->words).length) {
        return raise_slice_bounds(cpu, 0);
    }

    decimal_t number;
    bool overflow; /* never set: the number fits */
    trap_t trap;
    if (!read_decimal(cpu, source, &number, &trap)
        || !store_decimal(cpu, destination, &number, &overflow, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + source->word_count);
    return STEP_CONTINUE;
}

/* The padding, or PUTC's digit, on top of the stack, is not a decimal digit. */
static cpu_step_result_t raise_invalid_padding(cpu_t *cpu)
{
    trap_t trap;
    trap.reason = TRAP_INVALID_DECIMAL;
    trap.faulting_address = cpu_stack_address(cpu, 0);
    trap.instruction_address = cpu->instruction_address;
    return isa_take_trap(cpu, trap);
}

/*
 * MOVCL or MOVCR on two BCD slices: the source's first digits replace the
 * destination's first digits, as many as both have; for MOVCR, the last. The destination's other
 * digits are left alone and not checked. It gets the source's sign, but plus
 * if the number it then holds is zero. Like MOVC, this is all or nothing.
 *
 * MOVCLP and MOVCRP (`padding` is not NULL) replace the other digits too. A padding
 * digit above 9 raises trap 12, even if it is not needed.
 */
static cpu_step_result_t decimal_move_part_instruction(cpu_t *cpu, const stack_value_t *padding,
                                                       const stack_value_t *source,
                                                       const stack_value_t *destination,
                                                       move_alignment_t alignment)
{
    bcd_slice_t source_slice = bcd_slice_from_words(source->words);
    bcd_slice_t destination_slice = bcd_slice_from_words(destination->words);
    unsigned digit_count = source_slice.length < destination_slice.length ? source_slice.length
                                                                          : destination_slice.length;
    bool right_aligned = alignment == MOVE_RIGHT_ALIGNED;
    unsigned first_source_digit = right_aligned ? source_slice.length - digit_count : 0;
    unsigned first_digit = right_aligned ? destination_slice.length - digit_count : 0;
    unsigned word_count = bcd_slice_memory_words(&destination_slice);
    word_t memory_words[BCD_MAXIMUM_MEMORY_WORDS];
    decimal_t number;
    trap_t trap;
    unsigned padding_digit = padding != NULL ? padding->words[0] & 0xFu : 0;
    if (padding_digit > 9) {
        return raise_invalid_padding(cpu);
    }
    if (!read_decimal(cpu, source, &number, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    decimal_t result = { { 0 }, number.negative };
    for (unsigned position = 0; position < digit_count; position++) {
        result.digits[destination_slice.length - 1 - (first_digit + position)] =
            number.digits[source_slice.length - 1 - (first_source_digit + position)];
    }
    if (padding != NULL) {
        for (unsigned position = 0; position < destination_slice.length; position++) {
            if (position < first_digit || position >= first_digit + digit_count) {
                result.digits[destination_slice.length - 1 - position] = (uint8_t)padding_digit;
            }
        }
        first_digit = 0; /* the whole number is written */
        digit_count = destination_slice.length;
    }
    if (result.negative && decimal_is_zero(&result)) {
        if (!cpu_load_words(cpu, destination_slice.base_address, WRAP_AT_24_BITS, memory_words, word_count, &trap)) {
            return isa_take_trap(cpu, trap);
        }
        result.negative = !bcd_other_digits_are_zero(&destination_slice, first_digit, digit_count, memory_words);
    }

    word_t masks[BCD_MAXIMUM_MEMORY_WORDS];
    decimal_pack_part(&destination_slice, &result, first_digit, digit_count, memory_words, masks);
    if (!cpu_store_masked_words(cpu, destination_slice.base_address, WRAP_AT_24_BITS, memory_words, masks,
                                word_count, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    unsigned words_to_pop = (padding != NULL ? padding->word_count : 0) + source->word_count;
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + words_to_pop);
    set_move_flags(cpu, source_slice.length, destination_slice.length);
    return STEP_CONTINUE;
}

/* MOVC, MOVCL, MOVCLP, MOVCR and MOVCRP. */
static cpu_step_result_t execute_move_characters(cpu_t *cpu, uint8_t opcode)
{
    bool right_aligned = opcode == OPCODE_MOVCR || opcode == OPCODE_MOVCRP;
    move_alignment_t alignment = opcode == OPCODE_MOVC ? MOVE_WHOLE
                                 : right_aligned       ? MOVE_RIGHT_ALIGNED
                                                       : MOVE_LEFT_ALIGNED;
    stack_value_t padding_value;
    stack_value_t *padding = opcode == OPCODE_MOVCLP || opcode == OPCODE_MOVCRP ? &padding_value : NULL;
    stack_value_t source;
    stack_value_t destination;
    unsigned first_index = 0;
    trap_t trap;
    bool resumed = cpu_psw_flag(cpu, PSW_IN_PROGRESS);
    bool operands_read = resumed ? read_interrupted_operands(cpu, padding, &source, &destination, &first_index, &trap)
                                 : read_slices(cpu, 0, padding, &source, &destination, &trap);
    if (!operands_read) {
        return isa_take_trap(cpu, trap);
    }

    if (source.tag == TAG_CHARACTER_SLICE && destination.tag == TAG_CHARACTER_SLICE) {
        return character_move_instruction(cpu, padding, &source, &destination, alignment, resumed, first_index);
    }
    if (source.tag == TAG_BCD_SLICE && destination.tag == TAG_BCD_SLICE) {
        return alignment == MOVE_WHOLE
                   ? decimal_move_instruction(cpu, &source, &destination)
                   : decimal_move_part_instruction(cpu, padding, &source, &destination, alignment);
    }
    return raise_type_error(cpu);
}

/* ---- Filling (67) ------------------------------------------------------------------------
 *
 * FILL pops a word, the padding, and replaces every character of the string the
 * slice below points to with its low 8 bits, or every digit of the BCD number
 * with its low 4 bits. The slice stays on the stack. Flags are not changed.
 */

/* FILL on a BCD slice. The number becomes plus; what it was is not read. All or nothing. */
static cpu_step_result_t decimal_fill_instruction(cpu_t *cpu, const stack_value_t *padding,
                                                  const stack_value_t *destination)
{
    unsigned digit = padding->words[0] & 0xFu;
    if (digit > 9) {
        return raise_invalid_padding(cpu);
    }

    decimal_t number = { { 0 }, false };
    unsigned length = bcd_slice_from_words(destination->words).length;
    for (unsigned index = 0; index < length; index++) {
        number.digits[index] = (uint8_t)digit;
    }

    bool overflow; /* never set: the number fits */
    trap_t trap;
    if (!store_decimal(cpu, destination, &number, &overflow, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + padding->word_count);
    return STEP_CONTINUE;
}

static cpu_step_result_t execute_fill(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t padding;
    stack_value_t destination;
    unsigned first_index = 0;
    trap_t trap;
    bool resumed = cpu_psw_flag(cpu, PSW_IN_PROGRESS);
    bool operands_read = resumed ? read_interrupted_operands(cpu, &padding, NULL, &destination, &first_index, &trap)
                                 : read_slices(cpu, 0, &padding, NULL, &destination, &trap);
    if (!operands_read) {
        return isa_take_trap(cpu, trap);
    }

    if (destination.tag == TAG_CHARACTER_SLICE) {
        /* MOVCLP from an empty string, which takes no room on the stack. */
        const stack_value_t no_source = { .words = { 0 }, .word_count = 0, .tag = TAG_CHARACTER_SLICE };
        return character_move_instruction(cpu, &padding, &no_source, &destination, MOVE_ONLY_PADDING, resumed,
                                          first_index);
    }
    if (destination.tag == TAG_BCD_SLICE) {
        return decimal_fill_instruction(cpu, &padding, &destination);
    }
    return raise_type_error(cpu);
}

/* ---- Taking a slice apart (68) ----------------------------------------------------------
 *
 * GETC pushes the first character or digit the slice on top of the stack points
 * to, as a word, and makes the slice start at the next one, with a length 1
 * less. An empty slice raises trap 13 with the address of the slice. A digit
 * above 9 raises trap 12; the sign is not looked at. Z is set if that was the
 * last one, and cleared if not; the other flags are not changed. On any trap the
 * stack and flags are unchanged.
 */

/* Take the first character of a slice that is not empty. */
static bool take_character(cpu_t *cpu, character_slice_t *slice, word_t *character, trap_t *trap)
{
    word_t memory_word;
    uint8_t byte;
    if (!read_character(cpu, slice, 0, 0, &memory_word, &byte, trap)) {
        return false;
    }
    *character = byte;
    skip_characters(slice, 1);
    return true;
}

/* Take the first digit of a slice that is not empty. */
static bool take_digit(cpu_t *cpu, bcd_slice_t *slice, word_t *digit, trap_t *trap)
{
    virtual_address_t address = slice->base_address;
    word_t memory_word;
    if (!cpu_load_words(cpu, address, WRAP_AT_24_BITS, &memory_word, 1, trap)) {
        return false;
    }
    *digit = (word_t)bcd_slice_take_digit(slice, memory_word);
    if (*digit > 9) {
        trap->reason = TRAP_INVALID_DECIMAL;
        trap->faulting_address = address;
        trap->instruction_address = cpu->instruction_address;
        return false;
    }
    return true;
}

static cpu_step_result_t execute_get_character(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t value;
    word_t character;
    bool was_last;
    trap_t trap;
    if (!cpu_read_top_value(cpu, value.words, &value.word_count, &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    if (value.tag == TAG_CHARACTER_SLICE) {
        character_slice_t slice = character_slice_from_words(value.words);
        if (slice.length == 0) {
            return raise_slice_bounds(cpu, 0);
        }
        if (!take_character(cpu, &slice, &character, &trap)) {
            return isa_take_trap(cpu, trap);
        }
        character_slice_to_words(&slice, value.words);
        was_last = slice.length == 0;
    } else if (value.tag == TAG_BCD_SLICE) {
        bcd_slice_t slice = bcd_slice_from_words(value.words);
        if (slice.length == 0) {
            return raise_slice_bounds(cpu, 0);
        }
        if (!take_digit(cpu, &slice, &character, &trap)) {
            return isa_take_trap(cpu, trap);
        }
        bcd_slice_to_words(&slice, value.words);
        was_last = slice.length == 0;
    } else {
        return raise_type_error(cpu);
    }

    /* The new top is one word up; the slice stays where it was. */
    if (!cpu_store_value_pair(cpu, cpu_stack_address(cpu, 0xFFFFu), WRAP_AT_16_BITS, &character, 1, TAG_WORD,
                              value.words, value.word_count, value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu->stack_pointer = (word_t)(cpu->stack_pointer - 1);
    cpu_set_psw_flag(cpu, PSW_ZERO, was_last);
    return STEP_CONTINUE;
}

/* ---- Filling a slice piece by piece (69) ---------------------------------------------------
 *
 * PUTC is the inverse of GETC. It pops a word, writes its low 8 bits over the
 * first character, or its low 4 bits over the first digit, the slice below
 * points to, and makes the slice start at the next one, with a length 1 less. An
 * empty slice raises trap 13 with the address of the slice, and a digit above 9
 * trap 12 with the address of the word, both on the stack. The rest of the
 * memory word, such as a sign, is neither changed nor looked at. Z is set if that
 * was the last one, and cleared if not; the other flags are not changed. On any
 * trap nothing is changed.
 */
static cpu_step_result_t execute_put_character(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t character;
    stack_value_t value;
    trap_t trap;
    if (!read_two_operands(cpu, &character, &value, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (character.tag != TAG_WORD || (value.tag != TAG_CHARACTER_SLICE && value.tag != TAG_BCD_SLICE)) {
        return raise_type_error(cpu);
    }

    character_slice_t characters = { 0 };
    bcd_slice_t digits = { 0 };
    bool is_string = value.tag == TAG_CHARACTER_SLICE;
    if (is_string) {
        characters = character_slice_from_words(value.words);
    } else {
        digits = bcd_slice_from_words(value.words);
    }
    if ((is_string ? characters.length : digits.length) == 0) {
        return raise_slice_bounds(cpu, character.word_count);
    }
    if (!is_string && (character.words[0] & 0xFu) > 9) {
        return raise_invalid_padding(cpu);
    }

    /* Store the slice as it is first: if it cannot be updated, that faults before memory is changed. */
    virtual_address_t slice_address = cpu_stack_address(cpu, character.word_count);
    if (!cpu_store_value(cpu, slice_address, WRAP_AT_16_BITS, value.words, value.word_count, value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    bool written;
    bool was_last;
    if (is_string) {
        written = write_character(cpu, &characters, 0, (uint8_t)(character.words[0] & 0xFFu), &trap);
        skip_characters(&characters, 1);
        character_slice_to_words(&characters, value.words);
        was_last = characters.length == 0;
    } else {
        virtual_address_t address = digits.base_address;
        word_t memory_word;
        word_t mask;
        bcd_slice_put_digit(&digits, character.words[0] & 0xFu, &memory_word, &mask);
        written = cpu_store_masked_words(cpu, address, WRAP_AT_24_BITS, &memory_word, &mask, 1, &trap);
        bcd_slice_to_words(&digits, value.words);
        was_last = digits.length == 0;
    }
    if (!written || !pop_and_store_result(cpu, character.word_count, &value, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu_set_psw_flag(cpu, PSW_ZERO, was_last);
    return STEP_CONTINUE;
}

/*
 * TAKE (6A): pop a length, an unsigned word or double word, and make it the
 * length of the slice below, which keeps its start. DROP (6B): move the start of
 * the slice past that many characters or digits instead; it keeps its end. A
 * length greater than the slice's raises trap 13 with the address of the length
 * on the stack. Only the stack is accessed. Flags are not changed. On any trap nothing is changed.
 */
static cpu_step_result_t execute_take_or_drop(cpu_t *cpu, uint8_t opcode)
{
    stack_value_t length;
    stack_value_t value;
    trap_t trap;
    if (!read_two_operands(cpu, &length, &value, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!is_integer_type(length.tag)) {
        return raise_type_error(cpu);
    }
    uint32_t count = integer_value_of(&length);

    if (value.tag == TAG_CHARACTER_SLICE) {
        character_slice_t slice = character_slice_from_words(value.words);
        if (count > slice.length) {
            return raise_slice_bounds(cpu, 0);
        }
        if (opcode == OPCODE_TAKE) {
            slice.length = (word_t)count;
        } else {
            skip_characters(&slice, count);
        }
        character_slice_to_words(&slice, value.words);
    } else if (value.tag == TAG_BCD_SLICE) {
        bcd_slice_t slice = bcd_slice_from_words(value.words);
        if (count > slice.length) {
            return raise_slice_bounds(cpu, 0);
        }
        if (opcode == OPCODE_TAKE) {
            slice.length = count;
        } else {
            bcd_slice_skip_digits(&slice, count);
        }
        bcd_slice_to_words(&slice, value.words);
    } else {
        return raise_type_error(cpu);
    }

    if (!pop_and_store_result(cpu, length.word_count, &value, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* Whether `character` is one of the bytes of a word or double word. */
static bool is_byte_of(const stack_value_t *value, uint8_t character)
{
    for (unsigned index = 0; index < value->word_count; index++) {
        if ((value->words[index] & 0xFFu) == character || value->words[index] >> 8 == character) {
            return true;
        }
    }
    return false;
}

/*
 * SCAN (6C): pop a word or double word, and make the character slice below
 * start at its first character that equals any of the 2 or 4 bytes. SEEK (6D)
 * looks for the first that equals none of them instead. Z is cleared if there is
 * one; if not, Z is set and the slice becomes empty, at its old end. The other
 * flags are not changed, and nothing past the character found is read.
 *
 * These are long instructions. The restart index is the number of characters
 * already passed over. The slice changes only at the end; if storing it faults,
 * a resumed run starts at the character found, or at the end, and only does that.
 */
static cpu_step_result_t execute_scan_or_seek(cpu_t *cpu, uint8_t opcode)
{
    stack_value_t restart_index = { .words = { 0 }, .word_count = 0, .tag = TAG_WORD };
    stack_value_t wanted;
    stack_value_t value;
    trap_t trap;
    bool resumed = cpu_psw_flag(cpu, PSW_IN_PROGRESS);

    if (resumed && !cpu_read_stack_value(cpu, 0, restart_index.words, &restart_index.word_count, &restart_index.tag,
                                         &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (restart_index.tag != TAG_WORD) {
        return raise_type_error(cpu);
    }
    if (!cpu_read_stack_value(cpu, restart_index.word_count, wanted.words, &wanted.word_count, &wanted.tag, &trap)
        || !cpu_read_stack_value(cpu, restart_index.word_count + wanted.word_count, value.words, &value.word_count,
                                 &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!is_integer_type(wanted.tag) || value.tag != TAG_CHARACTER_SLICE) {
        return raise_type_error(cpu);
    }

    character_slice_t slice = character_slice_from_words(value.words);
    unsigned length = slice.length;
    unsigned first_index = restart_index.words[0] < length ? restart_index.words[0] : length;
    unsigned index;
    word_t memory_word = 0;
    bool found = false;

    cpu_set_psw_flag(cpu, PSW_IN_PROGRESS, true);

    for (index = first_index; index < length; index++) {
        if (should_stop_for_interrupt(cpu, first_index, index)) {
            return stop_for_interrupt(cpu, resumed, index);
        }
        uint8_t character;
        if (!read_character(cpu, &slice, index, first_index, &memory_word, &character, &trap)) {
            return stop_for_trap(cpu, resumed, index, trap);
        }
        if (is_byte_of(&wanted, character) == (opcode == OPCODE_SCAN)) {
            found = true;
            break;
        }
    }

    skip_characters(&slice, index);
    character_slice_to_words(&slice, value.words);
    if (!pop_and_store_result(cpu, restart_index.word_count + wanted.word_count, &value, &trap)) {
        return stop_for_trap(cpu, resumed, index, trap);
    }
    cpu_set_psw_flag(cpu, PSW_ZERO, !found);
    cpu_set_psw_flag(cpu, PSW_IN_PROGRESS, false);
    return STEP_CONTINUE;
}

/* Pop the source and combine it with the destination. */
static cpu_step_result_t two_operand_instruction(cpu_t *cpu, two_operand_operation_t operation)
{
    stack_value_t source;
    stack_value_t destination;
    trap_t trap;

    if (!read_two_operands(cpu, &source, &destination, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    if (is_integer_type(source.tag) && is_integer_type(destination.tag)) {
        return integer_arithmetic_instruction(cpu, operation, &source, &destination);
    }
    if (is_float_type(source.tag) && is_float_type(destination.tag)) {
        if (operation == OPERATION_COMPARE) {
            return float_compare_instruction(cpu, &source, &destination);
        }
        bool is_float_arithmetic = operation == OPERATION_ADD || operation == OPERATION_SUBTRACT
                                   || operation == OPERATION_MULTIPLY || operation == OPERATION_DIVIDE
                                   || operation == OPERATION_REMAINDER;
        if (!is_float_arithmetic) {
            return raise_type_error(cpu); /* no bitwise logic on floats */
        }
        return float_arithmetic_instruction(cpu, operation, &source, &destination);
    }
    if (source.tag == TAG_BCD_SLICE && destination.tag == TAG_BCD_SLICE) {
        return decimal_arithmetic_instruction(cpu, operation, &source, &destination);
    }
    if (source.tag == TAG_CHARACTER_SLICE && destination.tag == TAG_CHARACTER_SLICE
        && operation == OPERATION_COMPARE) {
        return character_compare_instruction(cpu, &source, &destination, false, 0);
    }
    if (source.tag == TAG_CHARACTER_SLICE && destination.tag == TAG_CHARACTER_SLICE && operation == OPERATION_ADD) {
        return character_move_instruction(cpu, NULL, &source, &destination, MOVE_APPEND, false, 0);
    }
    return raise_type_error(cpu);
}

/* ADD: pop the source and add it to the destination. */
static cpu_step_result_t execute_add(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    if (cpu_psw_flag(cpu, PSW_IN_PROGRESS)) {
        stack_value_t source;
        stack_value_t destination;
        unsigned first_index;
        trap_t trap;
        if (!read_interrupted_operands(cpu, NULL, &source, &destination, &first_index, &trap)) {
            return isa_take_trap(cpu, trap);
        }
        return character_move_instruction(cpu, NULL, &source, &destination, MOVE_APPEND, true, first_index);
    }
    return two_operand_instruction(cpu, OPERATION_ADD);
}

/* SUB: pop the source and subtract it from the destination. */
static cpu_step_result_t execute_subtract(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return two_operand_instruction(cpu, OPERATION_SUBTRACT);
}

/* AND, OR, XOR: pop the source and combine it bitwise with the destination. */
static cpu_step_result_t execute_and(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return two_operand_instruction(cpu, OPERATION_AND);
}

static cpu_step_result_t execute_or(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return two_operand_instruction(cpu, OPERATION_OR);
}

static cpu_step_result_t execute_xor(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return two_operand_instruction(cpu, OPERATION_XOR);
}

/* MUL: pop the source and multiply the destination by it. */
static cpu_step_result_t execute_multiply(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return two_operand_instruction(cpu, OPERATION_MULTIPLY);
}

/* DIV: pop the divisor and divide the dividend, the next item down, by it. */
static cpu_step_result_t execute_divide(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return two_operand_instruction(cpu, OPERATION_DIVIDE);
}

/* RMD: pop the divisor and replace the dividend with the remainder. */
static cpu_step_result_t execute_remainder(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return two_operand_instruction(cpu, OPERATION_REMAINDER);
}

/*
 * ASHL: pop a signed shift amount (a word or double word) and shift the
 * integer below it, keeping its type. A positive amount shifts left, filling
 * with zeros; a negative one shifts right, filling with copies of the sign
 * bit. N and Z come from the result, and V is set if a left shift changes
 * the sign bit at any point, which is when the result is not the value
 * times 2^amount. Amounts of the width or more shift everything out: left
 * gives 0, right gives all sign bits. (C is set by execute_shift.)
 */
static integer_result_t shift_arithmetic(uint32_t number, int64_t amount, unsigned bit_count)
{
    int64_t value = sign_extend_number(number, bit_count);
    uint32_t mask = width_mask_for(bit_count);

    if (amount >= 0) {
        if (amount >= bit_count) {
            integer_result_t result = make_integer_result(0, bit_count);
            result.overflow = value != 0;
            return result;
        }
        int64_t shifted = value * ((int64_t)1 << amount); /* |value| < 2^31 and amount < 32: no overflow */
        integer_result_t result = make_integer_result((uint32_t)shifted & mask, bit_count);
        result.overflow = shifted != sign_extend_number(result.number, bit_count);
        return result;
    }

    int64_t distance = -amount;
    if (distance >= bit_count) {
        return make_integer_result(value < 0 ? mask : 0, bit_count);
    }
    /* Shift the magnitude of the complement for negative values, so that the
       vacated bits fill with ones without relying on C's signed right shift. */
    int64_t shifted = value >= 0 ? value >> distance : ~((~value) >> distance);
    return make_integer_result((uint32_t)shifted & mask, bit_count);
}

/*
 * LSHL: as ASHL, but the value is treated as unsigned bits: both directions
 * fill the vacated bits with zeros. N and Z come from the result and V is
 * cleared. Amounts of the width or more give 0. (C is set by execute_shift.)
 */
static integer_result_t shift_logical(uint32_t number, int64_t amount, unsigned bit_count)
{
    int64_t distance = amount >= 0 ? amount : -amount;
    if (distance >= bit_count) {
        return make_integer_result(0, bit_count);
    }
    uint32_t shifted = amount >= 0 ? number << distance : number >> distance;
    return make_integer_result(shifted & width_mask_for(bit_count), bit_count);
}

/*
 * ROTL: as LSHL, but the bits moved out of one end come back in at the
 * other. Rotating by the width leaves the value as it was, so only the
 * amount modulo the width matters. N and Z come from the result and V is
 * cleared. C receives the last bit rotated out, which is where it landed:
 * the result's bit 0 after a left rotate, its top bit after a right one.
 * It is cleared for an amount of 0.
 */
static integer_result_t rotate(uint32_t number, int64_t amount, unsigned bit_count)
{
    uint32_t mask = width_mask_for(bit_count);
    int64_t left_distance = amount % (int64_t)bit_count;  /* -width < left_distance < width */
    if (left_distance < 0) {
        left_distance += bit_count;                       /* right by n is left by width - n */
    }

    uint32_t rotated = number;
    if (left_distance != 0) {
        rotated = ((number << left_distance) | (number >> (bit_count - left_distance))) & mask;
    }
    integer_result_t result = make_integer_result(rotated, bit_count);
    if (amount > 0) {
        result.carry = (rotated & 1u) != 0;
    } else if (amount < 0) {
        result.carry = (rotated >> (bit_count - 1)) != 0;
    }
    return result;
}

/*
 * ROTLC: rotate through carry. C joins the value as one more bit above its
 * top, making a ring of width + 1 bits: a left rotate moves the top bit into
 * C and C into bit 0, a right rotate the other way. Only the amount modulo
 * width + 1 matters, and an amount of 0 leaves the value and C as they were.
 * N and Z come from the result, V is cleared, and C is the bit left in it.
 */
static integer_result_t rotate_through_carry(uint32_t number, bool carry, int64_t amount, unsigned bit_count)
{
    unsigned ring_bits = bit_count + 1;
    uint64_t ring_mask = ((uint64_t)1 << ring_bits) - 1;
    uint64_t ring = ((uint64_t)carry << bit_count) | number;

    int64_t left_distance = amount % (int64_t)ring_bits;  /* -ring_bits < left_distance < ring_bits */
    if (left_distance < 0) {
        left_distance += ring_bits;                       /* right by n is left by ring_bits - n */
    }
    if (left_distance != 0) {
        ring = ((ring << left_distance) | (ring >> (ring_bits - left_distance))) & ring_mask;
    }

    integer_result_t result = make_integer_result((uint32_t)ring & width_mask_for(bit_count), bit_count);
    result.carry = (ring >> bit_count) != 0;
    return result;
}

/*
 * The last bit a shift moves out of the value: the one C receives. None
 * (0) for an amount of 0. Past the width the shift goes on moving out fill
 * bits: zeros, or for ASHL to the right, copies of the sign bit.
 */
static bool last_bit_shifted_out(uint32_t number, int64_t amount, unsigned bit_count, bool fill_with_sign)
{
    uint32_t sign_bit = (uint32_t)1 << (bit_count - 1);
    if (amount == 0) {
        return false;
    }
    if (amount > 0) {
        /* Shifting left by n moves out bit (width - n) last. */
        if (amount > bit_count) {
            return false;
        }
        return (number >> (bit_count - amount)) & 1u;
    }
    /* Shifting right by n moves out bit (n - 1) last. */
    int64_t distance = -amount;
    if (distance > bit_count) {
        return fill_with_sign && (number & sign_bit) != 0;
    }
    return (number >> (distance - 1)) & 1u;
}

/* ASHL, LSHL, ROTL and ROTLC: pop the amount and shift or rotate the integer below
   it. For the shifts, C gets the last bit shifted out. */
static cpu_step_result_t execute_shift(cpu_t *cpu, uint8_t opcode)
{
    stack_value_t amount;
    stack_value_t value;
    trap_t trap;

    if (!read_two_operands(cpu, &amount, &value, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!is_integer_type(amount.tag) || !is_integer_type(value.tag)) {
        return raise_type_error(cpu);
    }

    int64_t signed_amount = sign_extend_number(integer_value_of(&amount), amount.word_count * 16);
    unsigned bit_count = value.word_count * 16;
    uint32_t number = integer_value_of(&value);
    integer_result_t result;
    if (opcode == OPCODE_ROTL) {
        result = rotate(number, signed_amount, bit_count);
    } else if (opcode == OPCODE_ROTLC) {
        bool carry_in = (cpu_get_psw(cpu) & PSW_CARRY) != 0;
        result = rotate_through_carry(number, carry_in, signed_amount, bit_count);
    } else if (opcode == OPCODE_ASHL) {
        result = shift_arithmetic(number, signed_amount, bit_count);
        result.carry = last_bit_shifted_out(number, signed_amount, bit_count, true);
    } else {
        result = shift_logical(number, signed_amount, bit_count);
        result.carry = last_bit_shifted_out(number, signed_amount, bit_count, false);
    }
    return finish_integer_result(cpu, amount.word_count, &value, &result);
}

/*
 * FMAD: the stack holds the addend, the multiplicand and, on top, the
 * multiplier. The result, addend + multiplicand * multiplier, replaces the
 * addend; the other two are popped. It works as MUL then ADD would: the
 * multiplier may be no wider than the multiplicand, the multiplicand no
 * wider than the addend, and all three must be integers or all floats.
 */
static cpu_step_result_t integer_multiply_add(cpu_t *cpu, const stack_value_t *multiplier,
                                              const stack_value_t *multiplicand, const stack_value_t *addend)
{
    /*
     * The product is kept at the multiplicand's width, as MUL keeps it, then
     * added at the addend's width. V and C report an overflow in either step.
     */
    unsigned product_bits = multiplicand->word_count * 16;
    unsigned sum_bits = addend->word_count * 16;
    integer_result_t product = multiply_integers(integer_value_of(multiplicand),
                                                 sign_extend_to(multiplier, product_bits), product_bits);

    uint32_t widened_product = product.number;
    if (product_bits < sum_bits) {
        widened_product = (uint32_t)sign_extend_number(product.number, product_bits) & width_mask_for(sum_bits);
    }
    integer_result_t sum = add_integers(integer_value_of(addend), widened_product, 0, sum_bits);
    sum.overflow = sum.overflow || product.overflow;
    sum.carry = sum.carry || product.carry;

    unsigned words_to_pop = multiplier->word_count + multiplicand->word_count;
    return finish_integer_result(cpu, words_to_pop, addend, &sum);
}

/* Float FMAD: one rounding, after promoting both factors to the addend's type. */
static cpu_step_result_t float_multiply_add_instruction(cpu_t *cpu, const stack_value_t *multiplier,
                                                        const stack_value_t *multiplicand,
                                                        const stack_value_t *addend)
{
    stack_value_t result;
    result.tag = addend->tag;
    result.word_count = addend->word_count;

    float_operation_begin(cpu->math_control);
    word_t promoted_multiplicand[MAXIMUM_STACK_VALUE_WORDS];
    word_t promoted_multiplier[MAXIMUM_STACK_VALUE_WORDS];
    float_promote(multiplicand->tag, multiplicand->words, addend->tag, promoted_multiplicand);
    float_promote(multiplier->tag, multiplier->words, addend->tag, promoted_multiplier);
    float_multiply_add(addend->tag, promoted_multiplicand, promoted_multiplier, addend->words, result.words);

    unsigned words_to_pop = multiplier->word_count + multiplicand->word_count;
    return finish_float_result(cpu, words_to_pop, &result);
}

static cpu_step_result_t execute_fused_multiply_add(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t multiplier;
    stack_value_t multiplicand;
    stack_value_t addend;
    trap_t trap;

    if (!read_two_operands(cpu, &multiplier, &multiplicand, &trap)
        || !cpu_read_stack_value(cpu, multiplier.word_count + multiplicand.word_count, addend.words,
                                 &addend.word_count, &addend.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    if (multiplier.word_count > multiplicand.word_count || multiplicand.word_count > addend.word_count) {
        return raise_type_error(cpu); /* narrowing */
    }
    bool all_integers = is_integer_type(multiplier.tag) && is_integer_type(multiplicand.tag)
                        && is_integer_type(addend.tag);
    bool all_floats = is_float_type(multiplier.tag) && is_float_type(multiplicand.tag)
                      && is_float_type(addend.tag);
    if (all_integers) {
        return integer_multiply_add(cpu, &multiplier, &multiplicand, &addend);
    }
    if (all_floats) {
        return float_multiply_add_instruction(cpu, &multiplier, &multiplicand, &addend);
    }
    return raise_type_error(cpu);
}

/* CMP: compare the destination with the source, pop both, keep the flags. */
static cpu_step_result_t execute_compare(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    if (cpu_psw_flag(cpu, PSW_IN_PROGRESS)) {
        stack_value_t source;
        stack_value_t destination;
        unsigned first_index;
        trap_t trap;
        if (!read_interrupted_operands(cpu, NULL, &source, &destination, &first_index, &trap)) {
            return isa_take_trap(cpu, trap);
        }
        return character_compare_instruction(cpu, &source, &destination, true, first_index);
    }
    return two_operand_instruction(cpu, OPERATION_COMPARE);
}

/*
 * TST: pop a number and set the flags from it. Integers: N if negative, Z if
 * zero, V and C cleared. Floats are compared with zero as CMP compares
 * floats: N if negative, Z if +0 or -0, V if a NaN, C cleared; a signalling
 * NaN raises invalid (trap 10 if unmasked, with the stack unchanged). A BCD
 * slice: N and Z from the number it points to, V and C cleared. Any other type
 * is a type error.
 */
static cpu_step_result_t execute_test(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t value;
    trap_t trap;

    if (!cpu_read_stack_value(cpu, 0, value.words, &value.word_count, &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    bool negative;
    bool zero;
    bool unordered = false;

    if (is_integer_type(value.tag)) {
        uint32_t number = integer_value_of(&value);
        uint32_t sign_bit = 1u << (value.word_count * 16 - 1);
        negative = (number & sign_bit) != 0;
        zero = number == 0;
    } else if (is_float_type(value.tag)) {
        word_t zero_value[MAXIMUM_STACK_VALUE_WORDS] = { 0 };
        bool greater;
        bool trap_needed;
        float_operation_begin(cpu->math_control);
        float_compare(value.tag, value.words, zero_value, &negative, &zero, &greater, &unordered);
        cpu->math_control = float_operation_end(cpu->math_control, &trap_needed);
        if (trap_needed) {
            trap.reason = TRAP_FLOATING_POINT;
            trap.faulting_address = cpu_stack_address(cpu, 0);
            trap.instruction_address = cpu->instruction_address;
            return isa_take_trap(cpu, trap);
        }
    } else if (value.tag == TAG_BCD_SLICE) {
        decimal_t number;
        if (!read_decimal(cpu, &value, &number, &trap)) {
            return isa_take_trap(cpu, trap);
        }
        zero = decimal_is_zero(&number);
        negative = number.negative && !zero;
    } else {
        return raise_type_error(cpu);
    }

    cpu->stack_pointer = (word_t)(cpu->stack_pointer + value.word_count);
    set_arithmetic_flags(cpu, negative, zero, unordered, false);
    return STEP_CONTINUE;
}

/*
 * INC, DEC, COM and NEG replace the top item, which keeps its type.
 *
 *         Integer                           Float
 *   INC   value + 1, flags as ADD           value + 1.0
 *   DEC   value - 1, flags as SUB           value - 1.0
 *   COM   NOT value, V and C cleared        -value - 1.0
 *   NEG   0 - value, flags as SUB           sign flipped (no exceptions)
 *
 * The float forms of INC, DEC and COM round and raise exceptions as float
 * ADD does. Floats set N and Z from the result and clear V and C. Any other
 * type is a type error. On a trap the stack is unchanged.
 */
static cpu_step_result_t integer_one_operand(cpu_t *cpu, uint8_t opcode, const stack_value_t *value)
{
    unsigned bit_count = value->word_count * 16;
    uint32_t number = integer_value_of(value);
    integer_result_t result = { 0 };

    switch (opcode) {
    case OPCODE_INC:
        result = add_integers(number, 1, 0, bit_count);
        break;
    case OPCODE_DEC:
        result = subtract_integers(number, 1, bit_count);
        break;
    case OPCODE_COM:
        result = make_integer_result(~number & width_mask_for(bit_count), bit_count);
        break;
    case OPCODE_NEG:
        result = subtract_integers(0, number, bit_count);
        break;
    }
    return finish_integer_result(cpu, 0, value, &result);
}

static cpu_step_result_t float_one_operand(cpu_t *cpu, uint8_t opcode, const stack_value_t *value)
{
    stack_value_t result = *value;
    float_operation_begin(cpu->math_control);

    if (opcode == OPCODE_NEG || opcode == OPCODE_COM) {
        float_negate(result.tag, result.words);
    }
    if (opcode != OPCODE_NEG) {
        /* INC adds 1.0; DEC and COM add -1.0. */
        word_t operand[MAXIMUM_STACK_VALUE_WORDS];
        word_t one[MAXIMUM_STACK_VALUE_WORDS];
        for (unsigned index = 0; index < result.word_count; index++) {
            operand[index] = result.words[index];
        }
        float_from_integer(opcode == OPCODE_INC ? 1 : -1, result.tag, one);
        float_arithmetic(FLOAT_ADD, result.tag, operand, one, result.words);
    }
    return finish_float_result(cpu, 0, &result);
}

static cpu_step_result_t execute_one_operand(cpu_t *cpu, uint8_t opcode)
{
    stack_value_t value;
    trap_t trap;
    if (!cpu_read_stack_value(cpu, 0, value.words, &value.word_count, &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (is_integer_type(value.tag)) {
        return integer_one_operand(cpu, opcode, &value);
    }
    if (is_float_type(value.tag)) {
        return float_one_operand(cpu, opcode, &value);
    }
    return raise_type_error(cpu);
}

/* ---- Store (01-07) -----------------------------------------------------------
 *
 * ST pops a value and stores it in memory with its tags (the type tag on
 * the first word, invalid on the rest). The low 3 bits of the opcode give
 * the addressing mode:
 *
 *   1  ISEL:IX, then ISEL:IX += the value's size in words
 *   2  ISEL:IX + size * index, where the index is popped first (a word,
 *      sign-extended, or a double word)
 *   3  a pointer, popped first: a near pointer (word) is ISEL:pointer, a far
 *      pointer (double word) is its low 24 bits
 *   4  SSEL:(FP + disp)
 *   5  the pointer stored at SSEL:(FP + dispA), plus dispB. Its tag says
 *      whether it is near (word) or far (double word)
 *   6  ISEL:IX + disp
 *   7  CSEL:PC + disp, where CSEL:PC is the word holding the syllable just
 *      after the instruction (CB is ignored)
 *
 * Modes 4-7 have a displacement of one or two syllables (see
 * fetch_displacement), and mode 5 has two of them. Frame addresses wrap at
 * 16 bits within SSEL; the others are 24-bit addresses that carry into the selector.
 *
 * For modes 2 and 3 the program pushes the value first, then the index or
 * pointer. The pointer of mode 5 is not popped. Storing an activation record,
 * or using an index or pointer that is not an integer, is a type error. The store is all or nothing, flags
 * are not changed, and on any trap the stack and IX are unchanged.
 */

typedef enum {
    MODE_STACK         = 0, /* LDA only: SSEL:(SP + disp) */
    MODE_INDEX_ADVANCE = 1,
    MODE_SCALED_INDEX  = 2,
    MODE_POINTER       = 3,
    MODE_FRAME         = 4,
    MODE_FRAME_POINTER = 5,
    MODE_INDEX         = 6,
    MODE_PC_RELATIVE   = 7,
} addressing_mode_t;

#define ADDRESSING_MODE_MASK 0x07u

/*
 * A displacement is a signed number of words. If the first syllable's top
 * bit is 0, that syllable alone holds a 7-bit value (-64..63). If it is 1,
 * the first syllable's other 7 bits and all 8 bits of a second syllable
 * hold a 15-bit value (-16384..16383), high bits first.
 */
static bool fetch_displacement(cpu_t *cpu, int32_t *displacement, trap_t *trap)
{
    uint8_t first_syllable;
    if (!cpu_fetch_syllable(cpu, &first_syllable, trap)) {
        return false;
    }

    if ((first_syllable & 0x80u) == 0) {
        int32_t value = first_syllable & 0x7Fu;
        if ((value & 0x40) != 0) {
            value -= 0x80; /* sign-extend from 7 bits */
        }
        *displacement = value;
        return true;
    }

    uint8_t second_syllable;
    if (!cpu_fetch_syllable(cpu, &second_syllable, trap)) {
        return false;
    }
    int32_t value = ((first_syllable & 0x7Fu) << 8) | second_syllable;
    if ((value & 0x4000) != 0) {
        value -= 0x8000; /* sign-extend from 15 bits */
    }
    *displacement = value;
    return true;
}

/* The integer an index operand stands for: a word is sign-extended. */
static int32_t signed_index_of(const stack_value_t *index)
{
    if (index->word_count == 1) {
        return (int16_t)index->words[0];
    }
    return (int32_t)integer_value_of(index);
}

static virtual_address_t add_to_24_bit_address(virtual_address_t address, int64_t offset)
{
    return (virtual_address_t)(((int64_t)address + offset) & VIRTUAL_ADDRESS_MASK);
}

/* What an instruction supplies to work out an address with. */
typedef struct {
    int32_t displacement;  /* modes 0 and 4-7; for mode 5, dispB */
    stack_value_t operand; /* the index of mode 2, or the pointer of mode 3 or 5 */
    unsigned words_to_pop; /* the operand's size in modes 2 and 3, otherwise 0 */
} address_operands_t;

/* Modes 2 and 3 take an index or pointer from the top of the stack. */
static bool mode_pops_address_operand(addressing_mode_t mode)
{
    return mode == MODE_SCALED_INDEX || mode == MODE_POINTER;
}

/*
 * Work out the address for `mode`. `value_size` is the size in words of the
 * value being loaded or stored. *wrap says how a multi-word value's later words follow.
 */
static virtual_address_t effective_address(cpu_t *cpu, addressing_mode_t mode, const address_operands_t *operands,
                                           unsigned value_size, address_wrap_t *wrap)
{
    int32_t displacement = operands->displacement;
    virtual_address_t index_address = cpu_get_index_address(cpu);
    *wrap = WRAP_AT_24_BITS;

    switch (mode) {
    case MODE_INDEX_ADVANCE:
        return index_address;
    case MODE_SCALED_INDEX:
        return add_to_24_bit_address(index_address, (int64_t)value_size * signed_index_of(&operands->operand));
    case MODE_POINTER:
        return pointer_address(cpu, &operands->operand);
    case MODE_FRAME_POINTER:
        return add_to_24_bit_address(pointer_address(cpu, &operands->operand), displacement);
    case MODE_FRAME:
        *wrap = WRAP_AT_16_BITS;
        return ((virtual_address_t)cpu->stack_selector << 16) | (word_t)(cpu->frame_pointer + displacement);
    case MODE_STACK:
        *wrap = WRAP_AT_16_BITS;
        return cpu_stack_address(cpu, (unsigned)(word_t)displacement);
    case MODE_INDEX:
        return add_to_24_bit_address(index_address, displacement);
    case MODE_PC_RELATIVE: {
        /* CSEL:PC now names the word holding the syllable after the
           instruction; CB is ignored. */
        virtual_address_t code_address = ((virtual_address_t)cpu->code_selector << 16) | cpu->program_counter;
        return add_to_24_bit_address(code_address, displacement);
    }
    }
    return 0;
}

/*
 * The operand fetching shared by loads, stores and LDA: the displacements
 * (modes 0 and 4-7) and the index or pointer (modes 2 and 3, read from the top
 * of the stack but not yet popped, and mode 5, read from the frame). Returns
 * false with *trap filled in, but not taken, if that fails.
 */
static bool fetch_address_operands(cpu_t *cpu, addressing_mode_t mode, address_operands_t *operands, trap_t *trap)
{
    operands->displacement = 0;
    operands->words_to_pop = 0;

    int32_t frame_displacement = 0;
    if (mode == MODE_FRAME_POINTER && !fetch_displacement(cpu, &frame_displacement, trap)) {
        return false;
    }
    if ((mode == MODE_STACK || mode >= MODE_FRAME) && !fetch_displacement(cpu, &operands->displacement, trap)) {
        return false;
    }
    if (mode != MODE_FRAME_POINTER && !mode_pops_address_operand(mode)) {
        return true;
    }

    /* A frame slot is read as a stack value at that offset from SP. */
    unsigned offset = 0;
    if (mode == MODE_FRAME_POINTER) {
        offset = (word_t)(cpu->frame_pointer + frame_displacement - cpu->stack_pointer);
    }
    stack_value_t *operand = &operands->operand;
    if (!cpu_read_stack_value(cpu, offset, operand->words, &operand->word_count, &operand->tag, trap)) {
        return false;
    }
    if (!is_integer_type(operand->tag)) {
        *trap = type_error_trap(cpu);
        trap->faulting_address = cpu_stack_address(cpu, offset);
        return false;
    }
    if (mode_pops_address_operand(mode)) {
        operands->words_to_pop = operand->word_count;
    }
    return true;
}

static cpu_step_result_t execute_store(cpu_t *cpu, uint8_t opcode)
{
    addressing_mode_t mode = (addressing_mode_t)(opcode & ADDRESSING_MODE_MASK);
    trap_t trap;

    address_operands_t operands;
    if (!fetch_address_operands(cpu, mode, &operands, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    /* The value is below the index or pointer, if there is one. */
    stack_value_t value;
    if (!cpu_read_stack_value(cpu, operands.words_to_pop, value.words, &value.word_count,
                              &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (is_call_record(value.tag)) {
        return raise_type_error(cpu);
    }

    address_wrap_t wrap;
    virtual_address_t index_address = cpu_get_index_address(cpu);
    virtual_address_t address = effective_address(cpu, mode, &operands, value.word_count, &wrap);

    if (!cpu_store_value(cpu, address, wrap, value.words, value.word_count, value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    /* Nothing below can trap. */
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + operands.words_to_pop + value.word_count);
    if (mode == MODE_INDEX_ADVANCE) {
        cpu_set_index_address(cpu, add_to_24_bit_address(index_address, value.word_count));
    }
    return STEP_CONTINUE;
}

/* ---- Stack pointer adjustment (A0-A1) --------------------------------------------
 *
 * ADDS pops a signed integer and adds it to SP; ADDSD adds a signed inline
 * displacement (encoded as for ST). Both count words. The stack grows
 * downward, so a negative amount reserves space and a positive one removes
 * words. SP wraps at 16 bits. The words passed over are neither read nor
 * written, so reserved space holds whatever values and tags were there, and
 * an overflow is only noticed when the space is used. Flags are not changed.
 */

/* ADDS: the amount counts from SP as it is once the amount has been popped. */
static cpu_step_result_t execute_add_to_stack_pointer(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t amount;
    trap_t trap;
    if (!cpu_read_stack_value(cpu, 0, amount.words, &amount.word_count, &amount.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!is_integer_type(amount.tag)) {
        return raise_type_error(cpu);
    }
    /* SP is 16 bits, so only the low word of a double word matters. */
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + amount.word_count + amount.words[0]);
    return STEP_CONTINUE;
}

/* ADDSD disp */
static cpu_step_result_t execute_add_displacement_to_stack_pointer(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    int32_t displacement;
    trap_t trap;
    if (!fetch_displacement(cpu, &displacement, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + displacement);
    return STEP_CONTINUE;
}

/* ---- Call and jump through the stack (42-43) -----------------------------------
 *
 * CALLS pops the call target and calls it: a word is the PC of a procedure
 * in the current CSEL, a double word a far address (its low 24 bits). The
 * activation record takes the target's place on the stack and returns to
 * the syllable after the CALLS, with the caller's FP and CSEL. Privilege is
 * not changed. Any other type as the target is a type
 * error. Flags are not changed; on any trap nothing is changed.
 */
/*
 * Read a code address from the top of the stack, without popping it: a word
 * is a PC in the current CSEL, a double word a far address. Any other type is
 * a type error. Returns false with *trap filled in, but not taken, on any trap.
 */
static bool read_code_target(cpu_t *cpu, stack_value_t *target,
                             uint8_t *target_selector, word_t *target_counter, trap_t *trap)
{
    if (!cpu_read_stack_value(cpu, 0, target->words, &target->word_count, &target->tag, trap)) {
        return false;
    }
    if (!is_integer_type(target->tag)) {
        *trap = type_error_trap(cpu);
        return false;
    }

    *target_selector = cpu->code_selector;
    *target_counter = target->words[0];
    if (target->word_count == 2) {
        *target_selector = (uint8_t)(target->words[1] & 0xFFu);
    }
    return true;
}

static cpu_step_result_t execute_call_stack(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t target;
    uint8_t procedure_selector = 0;
    word_t procedure_counter = 0;
    trap_t trap;

    if (!read_code_target(cpu, &target, &procedure_selector, &procedure_counter, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!call_procedure(cpu, target.word_count, procedure_selector, procedure_counter, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/*
 * JMP (43): pop a code address (a word in the current CSEL, or a far
 * address) and continue there, at syllable 0. Flags and privilege are not
 * changed; any other type is a type error, with the stack unchanged.
 */
static cpu_step_result_t execute_jump(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t target;
    uint8_t target_selector = 0;
    word_t target_counter = 0;
    trap_t trap;

    if (!read_code_target(cpu, &target, &target_selector, &target_counter, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    /* Nothing below can trap. */
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + target.word_count);
    cpu->code_selector = target_selector;
    cpu->program_counter = target_counter;
    cpu_set_psw_flag(cpu, PSW_CODE_BYTE, false);
    return STEP_CONTINUE;
}

/* ---- Index register (A2-A6) ---------------------------------------------------
 *
 * POPX pops a near pointer (a word) into IX, leaving ISEL alone, or a far
 * pointer (a double word, top 8 bits ignored) into ISEL:IX. POPXS pops a
 * word into ISEL, ignoring its high byte. PSHX, PSHXL and PSHXS push IX,
 * ISEL:IX and ISEL. Any other type is a type error. Flags are not changed;
 * on a trap neither the stack nor the registers are changed.
 */

static cpu_step_result_t execute_pop_index(cpu_t *cpu, uint8_t opcode)
{
    stack_value_t value;
    trap_t trap;
    if (!cpu_read_stack_value(cpu, 0, value.words, &value.word_count, &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (value.tag != TAG_WORD && !(value.tag == TAG_DOUBLE_WORD && opcode == OPCODE_POPX)) {
        return raise_type_error(cpu);
    }

    /* Nothing below can trap. */
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + value.word_count);
    if (opcode == OPCODE_POPXS) {
        cpu->index_selector = (uint8_t)(value.words[0] & 0xFFu);
        return STEP_CONTINUE;
    }
    cpu->index = value.words[0];
    if (value.tag == TAG_DOUBLE_WORD) {
        cpu->index_selector = (uint8_t)(value.words[1] & 0xFFu);
    }
    return STEP_CONTINUE;
}

static cpu_step_result_t execute_push_index(cpu_t *cpu, uint8_t opcode)
{
    word_t words[2] = { cpu->index, cpu->index_selector };
    unsigned word_count = 1;
    word_tag_t tag = TAG_WORD;
    if (opcode == OPCODE_PSHXL) {
        word_count = 2;
        tag = TAG_DOUBLE_WORD;
    } else if (opcode == OPCODE_PSHXS) {
        words[0] = cpu->index_selector;
    }

    trap_t trap;
    if (!cpu_push_value(cpu, words, word_count, tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* ---- Math control register (98-9B) --------------------------------------------
 *
 * POPMC pops a word into MCR, ORMC and ANDMC pop a word and OR or AND it into
 * MCR, and PSHMC pushes MCR as a word. All 16 bits are moved as they are,
 * reserved bits included. Any other type is a type error. None is privileged,
 * and the PSW flags are not changed. Clearing a mask bit does not itself
 * raise the exception recorded in the last-exception field.
 */

static cpu_step_result_t execute_change_math_control(cpu_t *cpu, uint8_t opcode)
{
    stack_value_t value;
    trap_t trap;
    if (!cpu_read_stack_value(cpu, 0, value.words, &value.word_count, &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (value.tag != TAG_WORD) {
        return raise_type_error(cpu);
    }

    /* Nothing below can trap. */
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + value.word_count);
    switch (opcode) {
    case OPCODE_POPMC: cpu->math_control = value.words[0]; break;
    case OPCODE_ORMC:  cpu->math_control |= value.words[0]; break;
    case OPCODE_ANDMC: cpu->math_control &= value.words[0]; break;
    }
    return STEP_CONTINUE;
}

static cpu_step_result_t execute_push_math_control(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    trap_t trap;
    if (!cpu_push_value(cpu, &cpu->math_control, 1, TAG_WORD, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* ---- Program status word (9C-9F) ----------------------------------------------
 *
 * POPSW pops a word into PSW, ORSW and ANDSW pop a word and OR or AND it into
 * PSW, and PSHSW pushes PSW as a word. Any type but a word is a type error. On
 * a trap neither the stack nor PSW is changed.
 *
 * None is privileged, but in user mode they work on N, Z, V and C only: PSHSW
 * pushes the other bits as 0, and the rest leave them alone, whatever the
 * operand says.
 *
 * In supervisor mode every bit but CB is written as given, reserved bits
 * included. CB is left alone because it is part of the address of the next
 * instruction. The new mode, priority, EIE and VME apply from the next
 * instruction on. Changing VME does not flush the TLB (POPPD and FLSHPG do).
 */
#define PSW_CONDITION_FLAGS (PSW_NEGATIVE | PSW_ZERO | PSW_OVERFLOW | PSW_CARRY)

static cpu_step_result_t execute_change_status_word(cpu_t *cpu, uint8_t opcode)
{
    stack_value_t value;
    trap_t trap;
    if (!cpu_read_stack_value(cpu, 0, value.words, &value.word_count, &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (value.tag != TAG_WORD) {
        return raise_type_error(cpu);
    }

    /* Nothing below can trap. */
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + value.word_count);
    word_t old_psw = cpu_get_psw(cpu);
    word_t new_psw = value.words[0];
    if (opcode == OPCODE_ORSW) {
        new_psw |= old_psw;
    } else if (opcode == OPCODE_ANDSW) {
        new_psw &= old_psw;
    }
    word_t writable_bits = (old_psw & PSW_SUPERVISOR) != 0 ? (word_t)~PSW_CODE_BYTE : PSW_CONDITION_FLAGS;
    cpu_set_psw(cpu, (word_t)((new_psw & writable_bits) | (old_psw & ~writable_bits)));
    return STEP_CONTINUE;
}

static cpu_step_result_t execute_push_status_word(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    trap_t trap;
    word_t psw = cpu_get_psw(cpu);
    if ((psw & PSW_SUPERVISOR) == 0) {
        psw &= PSW_CONDITION_FLAGS;
    }
    if (!cpu_push_value(cpu, &psw, 1, TAG_WORD, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* ---- Flush Page (A7) ----------------------------------------------------------
 *
 * FLSHPG pops a near pointer (a word, relative to ISEL) or a far pointer (a
 * double word, top 8 bits ignored) and invalidates this CPU's TLB entry for
 * the page it points into, if there is one. The address is not translated, so
 * the page need not be present. Any other type is a type error. Privileged,
 * which is checked first. Flags are not changed; on a trap nothing is changed.
 */
static cpu_step_result_t execute_flush_page(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    stack_value_t pointer;
    trap_t trap;
    if (!cpu_psw_flag(cpu, PSW_SUPERVISOR)) {
        return raise_trap(cpu, TRAP_PRIVILEGED_INSTRUCTION);
    }
    if (!cpu_read_stack_value(cpu, 0, pointer.words, &pointer.word_count, &pointer.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!is_integer_type(pointer.tag)) {
        return raise_type_error(cpu);
    }

    /* Nothing below can trap. */
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + pointer.word_count);
    mmu_flush_tlb_entry(cpu, pointer_address(cpu, &pointer));
    return STEP_CONTINUE;
}

/* ---- Control registers (A8-AF) ------------------------------------------------
 *
 * These pop and push PDR, CGTR, ISP and ISSEL. All are privileged, which is
 * checked before anything else. Each takes a word, except that POPISP also
 * takes a double word (a far pointer) for ISSEL:ISP, as POPX does for ISEL:IX,
 * and PSHISPL pushes one. Any other type is a type error. Bits that a
 * register does not have are ignored when popped and pushed as 0. Flags are
 * not changed; on a trap neither the stack nor the registers are changed.
 *
 * POPPD always flushes the TLB, even if PDR keeps its value: the cached
 * translations came from the old page directory.
 */

static cpu_step_result_t execute_pop_control_register(cpu_t *cpu, uint8_t opcode)
{
    stack_value_t value;
    trap_t trap;
    if (!cpu_psw_flag(cpu, PSW_SUPERVISOR)) {
        return raise_trap(cpu, TRAP_PRIVILEGED_INSTRUCTION);
    }
    if (!cpu_read_stack_value(cpu, 0, value.words, &value.word_count, &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (value.tag != TAG_WORD && !(value.tag == TAG_DOUBLE_WORD && opcode == OPCODE_POPISP)) {
        return raise_type_error(cpu);
    }

    /* Nothing below can trap. */
    cpu->stack_pointer = (word_t)(cpu->stack_pointer + value.word_count);
    switch (opcode) {
    case OPCODE_POPPD:
        cpu->page_directory_register = value.words[0] & PDR_PHYSICAL_PAGE_MASK;
        mmu_flush_tlb(cpu);
        break;
    case OPCODE_POPCGT:
        cpu->call_gate_table_page = value.words[0];
        break;
    case OPCODE_POPISP:
        cpu->interrupt_stack_pointer = value.words[0];
        if (value.tag == TAG_DOUBLE_WORD) {
            cpu->interrupt_stack_selector = (uint8_t)(value.words[1] & 0xFFu);
        }
        break;
    case OPCODE_POPISPS:
        cpu->interrupt_stack_selector = (uint8_t)(value.words[0] & 0xFFu);
        break;
    }
    return STEP_CONTINUE;
}

static cpu_step_result_t execute_push_control_register(cpu_t *cpu, uint8_t opcode)
{
    word_t words[2] = { 0, 0 };
    unsigned word_count = 1;
    word_tag_t tag = TAG_WORD;
    trap_t trap;
    if (!cpu_psw_flag(cpu, PSW_SUPERVISOR)) {
        return raise_trap(cpu, TRAP_PRIVILEGED_INSTRUCTION);
    }

    switch (opcode) {
    case OPCODE_PSHPD:
        words[0] = cpu->page_directory_register;
        break;
    case OPCODE_PSHCGT:
        words[0] = cpu->call_gate_table_page;
        break;
    case OPCODE_PSHISPL:
        words[0] = cpu->interrupt_stack_pointer;
        words[1] = cpu->interrupt_stack_selector;
        word_count = 2;
        tag = TAG_DOUBLE_WORD;
        break;
    case OPCODE_PSHISPS:
        words[0] = cpu->interrupt_stack_selector;
        break;
    }
    if (!cpu_push_value(cpu, words, word_count, tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* ---- Relative branches (50, 52-5D) --------------------------------------------
 *
 * A branch is the opcode followed by a displacement in the same encoding as
 * a memory displacement (one or two syllables, see fetch_displacement), but
 * counting syllables. It is relative to the syllable after the branch, and
 * the target carries into CSEL. Opcodes come in pairs whose lowest bit
 * inverts the condition. Conditions refer to CMP destination, source
 * (C means "no borrow"); after a float CMP, V means unordered, and BLSS and
 * BLEQ are taken for a NaN, so test BVS first if that matters. Flags are
 * not changed.
 */

#define OPCODE_BR    0x50
#define OPCODE_BEQL  0x52
#define OPCODE_BNEQ  0x53
#define OPCODE_BLSS  0x54
#define OPCODE_BGEQ  0x55
#define OPCODE_BLEQ  0x56
#define OPCODE_BGTR  0x57
#define OPCODE_BLSSU 0x58
#define OPCODE_BGEQU 0x59
#define OPCODE_BLEQU 0x5A
#define OPCODE_BGTRU 0x5B
#define OPCODE_BVS   0x5C
#define OPCODE_BVC   0x5D
#define OPCODE_SOBGTR 0x5E
#define OPCODE_AOBLEQ 0x5F

/* Code addresses count syllables: 24 bits of word address and the CB bit. */
#define CODE_ADDRESS_MASK 0x1FFFFFFu

static bool branch_condition_holds(cpu_t *cpu, uint8_t opcode)
{
    bool negative = cpu_psw_flag(cpu, PSW_NEGATIVE);
    bool zero = cpu_psw_flag(cpu, PSW_ZERO);
    bool overflow = cpu_psw_flag(cpu, PSW_OVERFLOW);
    bool carry = cpu_psw_flag(cpu, PSW_CARRY);
    bool signed_less = negative != overflow;

    switch (opcode) {
    case OPCODE_BR:    return true;
    case OPCODE_BEQL:  return zero;
    case OPCODE_BNEQ:  return !zero;
    case OPCODE_BLSS:  return signed_less;
    case OPCODE_BGEQ:  return !signed_less;
    case OPCODE_BLEQ:  return zero || signed_less;
    case OPCODE_BGTR:  return !zero && !signed_less;
    case OPCODE_BLSSU: return !carry;
    case OPCODE_BGEQU: return carry;
    case OPCODE_BLEQU: return !carry || zero;
    case OPCODE_BGTRU: return carry && !zero;
    case OPCODE_BVS:   return overflow;
    case OPCODE_BVC:   return !overflow;
    }
    return false;
}

static cpu_step_result_t execute_branch(cpu_t *cpu, uint8_t opcode)
{
    trap_t trap;
    int32_t displacement;
    if (!fetch_displacement(cpu, &displacement, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    if (branch_condition_holds(cpu, opcode)) {
        /* The code address now names the syllable after the branch. */
        int64_t target = (int64_t)cpu_get_code_address(cpu) + displacement;
        cpu_set_code_address(cpu, (code_address_t)(target & CODE_ADDRESS_MASK));
    }
    return STEP_CONTINUE;
}

/* ---- Loop instructions (5E-5F) -------------------------------------------------
 *
 * SOBGTR dispA, dispB subtracts 1 from the counter at SSEL:(FP + dispA) and
 * branches by dispB if the result is greater than 0. AOBLEQ dispA, dispB
 * adds 1 and branches if the result is less than or equal to 0.
 *
 * The counter is a value on the stack, so its tag gives its type: a word or
 * a double word, compared as a signed number of that width. Any other type
 * is a type error. It is written back with its tags (all or nothing).
 *
 * dispA is a word displacement and dispB a syllable displacement, both in
 * the ST encoding (one or two syllables); dispB is relative to the syllable
 * after the instruction. N, Z and V are set from the result (V on signed
 * overflow); C is not changed. On a trap nothing is changed.
 */
static cpu_step_result_t execute_loop_branch(cpu_t *cpu, uint8_t opcode)
{
    bool subtract = opcode == OPCODE_SOBGTR;
    trap_t trap;

    int32_t counter_displacement;
    int32_t branch_displacement;
    if (!fetch_displacement(cpu, &counter_displacement, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!fetch_displacement(cpu, &branch_displacement, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    /* The counter is at FP + dispA; read it as a stack value at that offset from SP. */
    word_t counter_offset = (word_t)(cpu->frame_pointer + counter_displacement - cpu->stack_pointer);
    stack_value_t counter;
    if (!cpu_read_stack_value(cpu, counter_offset, counter.words, &counter.word_count, &counter.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!is_integer_type(counter.tag)) {
        trap.reason = TRAP_TYPE_ERROR;
        trap.faulting_address = cpu_stack_address(cpu, counter_offset);
        trap.instruction_address = cpu->instruction_address;
        return isa_take_trap(cpu, trap);
    }

    unsigned bit_count = counter.word_count * 16;
    uint32_t width_mask = bit_count == 32 ? 0xFFFFFFFFu : 0xFFFFu;
    uint32_t sign_bit = 1u << (bit_count - 1);
    uint32_t old_value = integer_value_of(&counter);
    uint32_t result = (subtract ? old_value - 1 : old_value + 1) & width_mask;

    stack_value_t new_counter = counter;
    new_counter.words[0] = low_word_of(result);
    new_counter.words[1] = high_word_of(result);
    if (!cpu_store_value(cpu, cpu_stack_address(cpu, counter_offset), WRAP_AT_16_BITS,
                         new_counter.words, new_counter.word_count, new_counter.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    /* Nothing below can trap. */
    bool negative = (result & sign_bit) != 0;
    bool zero = result == 0;
    /* Signed overflow: the most negative value minus 1, or the most positive plus 1. */
    bool overflow = subtract ? old_value == sign_bit : old_value == sign_bit - 1;
    set_arithmetic_flags(cpu, negative, zero, overflow, cpu_psw_flag(cpu, PSW_CARRY));

    bool greater_than_zero = !negative && !zero;
    bool take_branch = subtract ? greater_than_zero : !greater_than_zero;
    if (take_branch) {
        /* The code address now names the syllable after the instruction. */
        int64_t target = (int64_t)cpu_get_code_address(cpu) + branch_displacement;
        cpu_set_code_address(cpu, (code_address_t)(target & CODE_ADDRESS_MASK));
    }
    return STEP_CONTINUE;
}

/* ---- Load Effective Address (48-4F) ------------------------------------------
 *
 * LDA uses the ST format (mode 1-7 in the low 3 bits, a displacement for
 * modes 4-7) and pushes the address as a far pointer: a double word whose
 * low 24 bits are the address and top 8 bits are 0. It has no type and no
 * side effects: mode 1 does not advance IX, and mode 2 adds the index
 * unscaled. For modes 2 and 3 the index or pointer is popped and replaced
 * by the far pointer, so mode 3 turns a near pointer into a far one, as mode 5
 * does for one in the frame. No memory is accessed apart from the stack, and
 * flags are not changed.
 *
 * LDA also has a mode 0, which ST and LD do not: SSEL:(SP + disp), with SP as
 * it was before the address is pushed, wrapping at 16 bits.
 */
static cpu_step_result_t execute_load_address(cpu_t *cpu, uint8_t opcode)
{
    addressing_mode_t mode = (addressing_mode_t)(opcode & ADDRESSING_MODE_MASK);
    trap_t trap;

    address_operands_t operands;
    if (!fetch_address_operands(cpu, mode, &operands, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    /* A size of 1 makes mode 2's index unscaled; mode 1's advance is not applied. */
    address_wrap_t unused_wrap;
    virtual_address_t address = effective_address(cpu, mode, &operands, 1, &unused_wrap);

    word_t far_pointer[2];
    far_pointer[0] = low_word_of(address);
    far_pointer[1] = high_word_of(address);

    /* Replace the index or pointer (if any) with the far pointer. */
    word_t new_stack_pointer = (word_t)(cpu->stack_pointer + operands.words_to_pop - 2);
    virtual_address_t new_top = ((virtual_address_t)cpu->stack_selector << 16) | new_stack_pointer;
    if (!cpu_store_value(cpu, new_top, WRAP_AT_16_BITS, far_pointer, 2, TAG_DOUBLE_WORD, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu->stack_pointer = new_stack_pointer;
    return STEP_CONTINUE;
}

/* ---- Load (08-3F) -------------------------------------------------------------
 *
 * Opcodes 00mmmttt (bits from the MSB): mode mmm (1-7) in bits 2-4, type ttt
 * in bits 5-7. The modes are those of ST. The type codes are those of Load
 * Constant: 0 word, 1 double word, 2 float32, 3 float64, 4 float80; and
 * also 5 character slice and 6 BCD slice. 7 is reserved (illegal instruction).
 *
 * The load reads as many words as the type needs, whatever their tags, and
 * pushes them tagged with the instruction's type. Memory tags are not
 * trusted, since data written by DMA, for example, is all tagged as words.
 * For modes 2 and 3 the index or pointer is popped and the value pushed in
 * its place. Flags are not changed. On any trap the stack and IX are
 * unchanged.
 */

#define LOAD_MODE_SHIFT 3
#define LOAD_TYPE_MASK  0x07u

/* The type for a type code (the low 3 bits of a load or Load Constant
   opcode), or TAG_INVALID if the code is reserved. */
static word_tag_t type_for_type_code(unsigned type_code)
{
    switch (type_code) {
    case 0: return TAG_WORD;
    case 1: return TAG_DOUBLE_WORD;
    case 2: return TAG_FLOAT_32;
    case 3: return TAG_FLOAT_64;
    case 4: return TAG_FLOAT_80;
    /* LD only: there is no such Load Constant or Load Zero */
    case 5: return TAG_CHARACTER_SLICE;
    case 6: return TAG_BCD_SLICE;
    }
    return TAG_INVALID;
}

static cpu_step_result_t execute_load(cpu_t *cpu, uint8_t opcode)
{
    addressing_mode_t mode = (addressing_mode_t)((opcode >> LOAD_MODE_SHIFT) & ADDRESSING_MODE_MASK);
    word_tag_t type_tag = type_for_type_code(opcode & LOAD_TYPE_MASK);
    if (type_tag == TAG_INVALID) {
        return raise_trap(cpu, TRAP_ILLEGAL_INSTRUCTION);
    }
    unsigned value_size = tag_value_size_in_words(type_tag);
    trap_t trap;

    address_operands_t operands;
    if (!fetch_address_operands(cpu, mode, &operands, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    address_wrap_t wrap;
    virtual_address_t index_address = cpu_get_index_address(cpu);
    virtual_address_t address = effective_address(cpu, mode, &operands, value_size, &wrap);

    word_t value[MAXIMUM_STACK_VALUE_WORDS];
    if (!cpu_load_words(cpu, address, wrap, value, value_size, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    /* Replace the index or pointer (if any) with the value: write the value
       at its new place first, then move SP, so a fault changes nothing. */
    word_t new_stack_pointer = (word_t)(cpu->stack_pointer + operands.words_to_pop - value_size);
    virtual_address_t new_top = ((virtual_address_t)cpu->stack_selector << 16) | new_stack_pointer;
    if (!cpu_store_value(cpu, new_top, WRAP_AT_16_BITS, value, value_size, type_tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    /* Nothing below can trap. */
    cpu->stack_pointer = new_stack_pointer;
    if (mode == MODE_INDEX_ADVANCE) {
        cpu_set_index_address(cpu, add_to_24_bit_address(index_address, value_size));
    }
    return STEP_CONTINUE;
}

/* ---- Conversions (C8-CE) -------------------------------------------------------
 *
 * Each replaces the top item with an integer of the target type.
 *
 *   Source       CVTW            CVTWU           CVTL             CVTLU
 *                (signed word)   (unsigned word) (signed dword)   (unsigned dword)
 *   word         unchanged       unchanged       sign-extended    zero-extended
 *   double word  low 16 bits     low 16 bits     unchanged        unchanged
 *   float        truncated toward zero (whatever the MCR says), then saturated
 *                to the target's range; a NaN gives 0 and is out of range
 *   BCD slice    the low bits of the number it points to; CVTW and CVTL only
 *
 * Out of range means the value is not in the target's range: -32768..32767
 * for CVTW, 0..65535 for CVTWU (for a double word: its high word is not 0),
 * -2^31..2^31-1 for CVTL, 0..2^32-1 for CVTLU (an integer source always
 * fits). The signed conversions set V if the value was out of range and
 * clear C; the unsigned ones set C and clear V. All set N and Z from the
 * result. No floating-point exception is raised. Any other type is a type
 * error. On a trap the stack is unchanged.
 */

typedef enum {
    CONVERT_TO_WORD,
    CONVERT_TO_UNSIGNED_WORD,
    CONVERT_TO_DOUBLE_WORD,
    CONVERT_TO_UNSIGNED_DOUBLE_WORD,
} conversion_t;

static cpu_step_result_t convert_to_integer(cpu_t *cpu, conversion_t conversion)
{
    stack_value_t value;
    trap_t trap;
    if (!cpu_read_stack_value(cpu, 0, value.words, &value.word_count, &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    unsigned result_words = 1;
    word_tag_t result_tag = TAG_WORD;
    int64_t minimum = -32768;
    int64_t maximum = 32767;
    if (conversion == CONVERT_TO_UNSIGNED_WORD) {
        minimum = 0;
        maximum = 65535;
    } else if (conversion == CONVERT_TO_DOUBLE_WORD) {
        result_words = 2;
        result_tag = TAG_DOUBLE_WORD;
        minimum = INT32_MIN;
        maximum = INT32_MAX;
    } else if (conversion == CONVERT_TO_UNSIGNED_DOUBLE_WORD) {
        result_words = 2;
        result_tag = TAG_DOUBLE_WORD;
        minimum = 0;
        maximum = UINT32_MAX;
    }
    bool unsigned_result = conversion == CONVERT_TO_UNSIGNED_WORD
                           || conversion == CONVERT_TO_UNSIGNED_DOUBLE_WORD;

    uint32_t result = 0;
    bool out_of_range = false;

    if (is_integer_type(value.tag) && conversion == CONVERT_TO_UNSIGNED_DOUBLE_WORD) {
        /* Zero-extend a word; a double word is taken as it is. Both always fit. */
        result = integer_value_of(&value);
    } else if (is_integer_type(value.tag)) {
        /* Sign-extend a word; a double word is taken as it is. */
        int64_t number = (int32_t)sign_extend_to(&value, 32);
        if (conversion == CONVERT_TO_UNSIGNED_WORD) {
            /* For CVTWU a word passes unchanged; a double word must have a zero high word. */
            out_of_range = value.word_count == 2 && high_word_of((uint32_t)number) != 0;
        } else {
            out_of_range = number < minimum || number > maximum;
        }
        result = (uint32_t)number; /* the low bits are kept */
    } else if (is_float_type(value.tag)) {
        int64_t number;
        if (!float_truncate_to_integer(value.tag, value.words, &number)) {
            number = 0; /* NaN */
            out_of_range = true;
        } else if (number < minimum) {
            number = minimum;
            out_of_range = true;
        } else if (number > maximum) {
            number = maximum;
            out_of_range = true;
        }
        result = (uint32_t)number;
    } else if (value.tag == TAG_BCD_SLICE && !unsigned_result) {
        decimal_t number;
        if (!read_decimal(cpu, &value, &number, &trap)) {
            return isa_take_trap(cpu, trap);
        }
        out_of_range = !decimal_to_integer(&number, (int32_t)minimum, (int32_t)maximum, &result);
    } else {
        return raise_type_error(cpu);
    }

    word_t result_value[2];
    result_value[0] = low_word_of(result);
    result_value[1] = high_word_of(result);
    if (result_words == 1) {
        result &= 0xFFFFu;
    }

    /* Replace the value with the result: write it first, then move SP. */
    word_t new_stack_pointer = (word_t)(cpu->stack_pointer + value.word_count - result_words);
    virtual_address_t new_top = ((virtual_address_t)cpu->stack_selector << 16) | new_stack_pointer;
    if (!cpu_store_value(cpu, new_top, WRAP_AT_16_BITS, result_value, result_words, result_tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu->stack_pointer = new_stack_pointer;

    uint32_t sign_bit = result_words == 1 ? 0x8000u : 0x80000000u;
    bool negative = (result & sign_bit) != 0;
    bool zero = result == 0;
    if (unsigned_result) {
        set_arithmetic_flags(cpu, negative, zero, false, out_of_range);
    } else {
        set_arithmetic_flags(cpu, negative, zero, out_of_range, false);
    }
    return STEP_CONTINUE;
}

static cpu_step_result_t execute_convert_word(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return convert_to_integer(cpu, CONVERT_TO_WORD);
}

static cpu_step_result_t execute_convert_word_unsigned(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return convert_to_integer(cpu, CONVERT_TO_UNSIGNED_WORD);
}

static cpu_step_result_t execute_convert_long(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return convert_to_integer(cpu, CONVERT_TO_DOUBLE_WORD);
}

static cpu_step_result_t execute_convert_long_unsigned(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return convert_to_integer(cpu, CONVERT_TO_UNSIGNED_DOUBLE_WORD);
}

/*
 * CVTSF, CVTDF and CVTEF replace the top item with a float of the target
 * type. Integers are signed (a word is sign-extended). Narrowing a float, or
 * converting a double word to float32, rounds as the MCR says; widening is
 * exact, and the same type is copied unchanged. Exceptions are handled as in
 * float arithmetic: recorded in the MCR, and trap 10 (with the stack
 * unchanged) if unmasked. N and Z come from the result; V and C are cleared.
 * Any other type is a type error.
 */
static cpu_step_result_t convert_to_float(cpu_t *cpu, word_tag_t target_tag)
{
    stack_value_t value;
    trap_t trap;
    if (!cpu_read_stack_value(cpu, 0, value.words, &value.word_count, &value.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }

    stack_value_t result;
    result.tag = target_tag;
    result.word_count = tag_value_size_in_words(target_tag);

    float_operation_begin(cpu->math_control);
    if (is_integer_type(value.tag)) {
        int32_t number = (int32_t)sign_extend_to(&value, 32);
        float_from_integer(number, target_tag, result.words);
    } else if (is_float_type(value.tag)) {
        float_convert(value.tag, value.words, target_tag, result.words);
    } else {
        return raise_type_error(cpu);
    }
    bool trap_needed;
    cpu->math_control = float_operation_end(cpu->math_control, &trap_needed);

    if (trap_needed) {
        trap.reason = TRAP_FLOATING_POINT;
        trap.faulting_address = cpu_stack_address(cpu, 0);
        trap.instruction_address = cpu->instruction_address;
        return isa_take_trap(cpu, trap);
    }

    /* Replace the value with the result: write it first, then move SP. */
    word_t new_stack_pointer = (word_t)(cpu->stack_pointer + value.word_count - result.word_count);
    virtual_address_t new_top = ((virtual_address_t)cpu->stack_selector << 16) | new_stack_pointer;
    if (!cpu_store_value(cpu, new_top, WRAP_AT_16_BITS, result.words, result.word_count, result.tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    cpu->stack_pointer = new_stack_pointer;

    bool negative;
    bool zero;
    float_classify(result.tag, result.words, &negative, &zero);
    set_arithmetic_flags(cpu, negative, zero, false, false);
    return STEP_CONTINUE;
}

static cpu_step_result_t execute_convert_float(cpu_t *cpu, uint8_t opcode)
{
    word_tag_t target_tag = TAG_FLOAT_32;
    if (opcode == OPCODE_CVTDF) {
        target_tag = TAG_FLOAT_64;
    } else if (opcode == OPCODE_CVTEF) {
        target_tag = TAG_FLOAT_80;
    }
    return convert_to_float(cpu, target_tag);
}

/* ---- Load Constant (C0-C4) ----------------------------------------------- */

/* The type each Load Constant opcode pushes is its low 3 bits, coded as for
   the loads; its size comes from the tag. */
static word_tag_t load_constant_type(uint8_t opcode)
{
    return type_for_type_code(opcode & LOAD_TYPE_MASK);
}

/*
 * Push the inline constant that follows the opcode. The bits are pushed
 * exactly as written (a signalling NaN stays one). Flags are not changed.
 */
static cpu_step_result_t execute_load_constant(cpu_t *cpu, uint8_t opcode)
{
    word_tag_t type_tag = load_constant_type(opcode);
    unsigned word_count = tag_value_size_in_words(type_tag);
    word_t constant[MAXIMUM_CONSTANT_WORDS];
    trap_t trap;

    for (unsigned word_index = 0; word_index < word_count; word_index++) {
        if (!fetch_constant_word(cpu, &constant[word_index], &trap)) {
            return isa_take_trap(cpu, trap);
        }
    }

    if (!cpu_push_value(cpu, constant, word_count, type_tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* ---- Records (C5-C7) -----------------------------------------------------------
 *
 * SPLTR, MKR and MKIR convert between a call record on top of the stack and
 * its separate words, in place: the words keep their bits (reserved ones
 * too) and their order, with word 0 (the return PC) on top. Only the tags
 * change; SP and the flags do not. If anything traps, nothing is changed.
 */

/* SPLTR: turn the activation or interrupt record on top into 3 or 6 words. */
static cpu_step_result_t execute_split_record(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    word_t record_words[MAXIMUM_STACK_VALUE_WORDS];
    unsigned word_count;
    word_tag_t type_tag;
    trap_t trap;

    if (!cpu_read_top_value(cpu, record_words, &word_count, &type_tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    if (!is_call_record(type_tag)) {
        return raise_type_error(cpu);
    }
    if (!cpu_store_separate_words(cpu, cpu_stack_address(cpu, 0), WRAP_AT_16_BITS,
                                  record_words, word_count, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/*
 * Turn the top words of the stack into one record of type `record_tag`: the
 * work shared by MKR and MKIR. A type error if any of them is not a word.
 */
static cpu_step_result_t make_record(cpu_t *cpu, word_tag_t record_tag)
{
    word_t record_words[MAXIMUM_STACK_VALUE_WORDS];
    unsigned word_count = tag_value_size_in_words(record_tag);
    trap_t trap;

    for (unsigned word_index = 0; word_index < word_count; word_index++) {
        tagged_word_t word;
        if (!cpu_read_memory(cpu, cpu_stack_address(cpu, word_index), ACCESS_READ, &word, &trap)) {
            return isa_take_trap(cpu, trap);
        }
        if (word.tag != TAG_WORD) {
            return raise_type_error(cpu);
        }
        record_words[word_index] = word.value;
    }

    if (!cpu_store_value(cpu, cpu_stack_address(cpu, 0), WRAP_AT_16_BITS,
                         record_words, word_count, record_tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* MKR: make an activation record of the top three words. */
static cpu_step_result_t execute_make_record(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    return make_record(cpu, TAG_ACTIVATION_RECORD);
}

/* MKIR: make an interrupt record of the top six words. Privileged. */
static cpu_step_result_t execute_make_interrupt_record(cpu_t *cpu, uint8_t opcode)
{
    (void)opcode;
    if (!cpu_psw_flag(cpu, PSW_SUPERVISOR)) {
        return raise_trap(cpu, TRAP_PRIVILEGED_INSTRUCTION);
    }
    return make_record(cpu, TAG_INTERRUPT_RECORD);
}

/* ---- Load Zero (D0-D4) --------------------------------------------------------
 *
 * LDZW, LDZL, LDZSF, LDZDF and LDZEF push a zero of the type in the low 3
 * bits (coded as for LD and Load Constant), tagged with that type: one
 * syllable, used for example to reserve a typed slot for a procedure's
 * result. Flags are not changed.
 */
static cpu_step_result_t execute_load_zero(cpu_t *cpu, uint8_t opcode)
{
    word_tag_t type_tag = type_for_type_code(opcode & LOAD_TYPE_MASK);
    unsigned word_count = tag_value_size_in_words(type_tag);
    word_t zero[MAXIMUM_STACK_VALUE_WORDS] = { 0 };
    trap_t trap;

    if (!cpu_push_value(cpu, zero, word_count, type_tag, &trap)) {
        return isa_take_trap(cpu, trap);
    }
    return STEP_CONTINUE;
}

/* ---- Dispatch ------------------------------------------------------------------ */

void isa_initialize(void)
{
    for (int opcode = 0; opcode < OPCODE_COUNT; opcode++) {
        opcode_table[opcode] = execute_illegal;
    }
    opcode_table[OPCODE_HLT] = execute_halt;
    opcode_table[OPCODE_NOP] = execute_nop;
    opcode_table[OPCODE_RET] = execute_return;
    opcode_table[OPCODE_RETDL] = execute_return_and_delete;
    opcode_table[OPCODE_CALLS] = execute_call_stack;
    opcode_table[OPCODE_JMP] = execute_jump;

    for (int opcode = 0x01; opcode <= 0x07; opcode++) {
        opcode_table[opcode] = execute_store;
    }
    for (int opcode = 0x08; opcode <= 0x3F; opcode++) {
        opcode_table[opcode] = execute_load;
    }
    for (int opcode = 0x48; opcode <= 0x4F; opcode++) {
        opcode_table[opcode] = execute_load_address;
    }
    opcode_table[OPCODE_BR] = execute_branch;
    for (int opcode = OPCODE_BEQL; opcode <= OPCODE_BVC; opcode++) {
        opcode_table[opcode] = execute_branch;
    }
    opcode_table[OPCODE_SOBGTR] = execute_loop_branch;
    opcode_table[OPCODE_AOBLEQ] = execute_loop_branch;

    opcode_table[OPCODE_MKCS] = execute_make_character_slice;
    opcode_table[OPCODE_MKPS] = execute_make_bcd_slice;
    opcode_table[OPCODE_MOVC] = execute_move_characters;
    opcode_table[OPCODE_MOVCL] = execute_move_characters;
    opcode_table[OPCODE_MOVCLP] = execute_move_characters;
    opcode_table[OPCODE_MOVCR] = execute_move_characters;
    opcode_table[OPCODE_MOVCRP] = execute_move_characters;
    opcode_table[OPCODE_FILL] = execute_fill;
    opcode_table[OPCODE_GETC] = execute_get_character;
    opcode_table[OPCODE_PUTC] = execute_put_character;
    opcode_table[OPCODE_TAKE] = execute_take_or_drop;
    opcode_table[OPCODE_DROP] = execute_take_or_drop;
    opcode_table[OPCODE_SCAN] = execute_scan_or_seek;
    opcode_table[OPCODE_SEEK] = execute_scan_or_seek;

    opcode_table[OPCODE_CPY] = execute_copy;
    opcode_table[OPCODE_DLT] = execute_delete;
    opcode_table[OPCODE_INC] = execute_one_operand;
    opcode_table[OPCODE_DEC] = execute_one_operand;
    opcode_table[OPCODE_COM] = execute_one_operand;
    opcode_table[OPCODE_NEG] = execute_one_operand;
    opcode_table[OPCODE_TST] = execute_test;
    opcode_table[OPCODE_CPYP] = execute_copy_pair;
    opcode_table[OPCODE_DLTP] = execute_delete_pair;
    opcode_table[OPCODE_SWP] = execute_swap;
    opcode_table[OPCODE_ADD] = execute_add;
    opcode_table[OPCODE_SUB] = execute_subtract;
    opcode_table[OPCODE_AND] = execute_and;
    opcode_table[OPCODE_OR] = execute_or;
    opcode_table[OPCODE_XOR] = execute_xor;
    opcode_table[OPCODE_CMP] = execute_compare;
    opcode_table[OPCODE_MUL] = execute_multiply;
    opcode_table[OPCODE_FMAD] = execute_fused_multiply_add;
    opcode_table[OPCODE_DIV] = execute_divide;
    opcode_table[OPCODE_RMD] = execute_remainder;
    opcode_table[OPCODE_ASHL] = execute_shift;
    opcode_table[OPCODE_LSHL] = execute_shift;
    opcode_table[OPCODE_ROTL] = execute_shift;
    opcode_table[OPCODE_ROTLC] = execute_shift;

    opcode_table[OPCODE_POPMC] = execute_change_math_control;
    opcode_table[OPCODE_PSHMC] = execute_push_math_control;
    opcode_table[OPCODE_ORMC] = execute_change_math_control;
    opcode_table[OPCODE_ANDMC] = execute_change_math_control;
    opcode_table[OPCODE_POPSW] = execute_change_status_word;
    opcode_table[OPCODE_PSHSW] = execute_push_status_word;
    opcode_table[OPCODE_ORSW] = execute_change_status_word;
    opcode_table[OPCODE_ANDSW] = execute_change_status_word;

    opcode_table[OPCODE_ADDS] = execute_add_to_stack_pointer;
    opcode_table[OPCODE_ADDSD] = execute_add_displacement_to_stack_pointer;
    opcode_table[OPCODE_POPX] = execute_pop_index;
    opcode_table[OPCODE_POPXS] = execute_pop_index;
    opcode_table[OPCODE_PSHX] = execute_push_index;
    opcode_table[OPCODE_PSHXL] = execute_push_index;
    opcode_table[OPCODE_PSHXS] = execute_push_index;
    opcode_table[OPCODE_FLSHPG] = execute_flush_page;
    opcode_table[OPCODE_POPPD] = execute_pop_control_register;
    opcode_table[OPCODE_POPCGT] = execute_pop_control_register;
    opcode_table[OPCODE_POPISP] = execute_pop_control_register;
    opcode_table[OPCODE_POPISPS] = execute_pop_control_register;
    opcode_table[OPCODE_PSHPD] = execute_push_control_register;
    opcode_table[OPCODE_PSHCGT] = execute_push_control_register;
    opcode_table[OPCODE_PSHISPL] = execute_push_control_register;
    opcode_table[OPCODE_PSHISPS] = execute_push_control_register;

    opcode_table[OPCODE_LDCW] = execute_load_constant;
    opcode_table[OPCODE_LDCL] = execute_load_constant;
    opcode_table[OPCODE_LDCSF] = execute_load_constant;
    opcode_table[OPCODE_LDCDF] = execute_load_constant;
    opcode_table[OPCODE_LDCEF] = execute_load_constant;
    opcode_table[OPCODE_SPLTR] = execute_split_record;
    opcode_table[OPCODE_MKR] = execute_make_record;
    opcode_table[OPCODE_MKIR] = execute_make_interrupt_record;
    opcode_table[OPCODE_CVTW] = execute_convert_word;
    opcode_table[OPCODE_CVTWU] = execute_convert_word_unsigned;
    opcode_table[OPCODE_CVTL] = execute_convert_long;
    opcode_table[OPCODE_CVTLU] = execute_convert_long_unsigned;
    opcode_table[OPCODE_CVTSF] = execute_convert_float;
    opcode_table[OPCODE_CVTDF] = execute_convert_float;
    opcode_table[OPCODE_CVTEF] = execute_convert_float;
    opcode_table[OPCODE_CVTD] = execute_convert_decimal;
    for (int opcode = 0xD0; opcode <= 0xD4; opcode++) {
        opcode_table[opcode] = execute_load_zero;
    }

    /* CALLF takes all of F0-FF: the low 4 bits are part of its operand. */
    for (int opcode = 0xF0; opcode <= 0xFF; opcode++) {
        opcode_table[opcode] = execute_call_far;
    }
}

cpu_step_result_t isa_execute(cpu_t *cpu, uint8_t opcode)
{
    instruction_handler_t handler = opcode_table[opcode];
    return handler(cpu, opcode);
}

/*
 * Trap entry
 * ----------
 * Trap number n enters the handler at privileged gate 2048 + n, on the
 * interrupt stack (see enter_privileged). Software raises a trap the same
 * way, with CALLF 2048 + n.
 *
 * Traps are precise: the code address first goes back to the first syllable
 * of the trapping instruction, and that is where the interrupt record
 * returns to, so RET re-runs the instruction (after a page fault has been
 * fixed, for example).
 *
 * Below the interrupt record, the faulting address is pushed as a double
 * word; the handler finds it at FP + 6. RET discards it with the rest of the
 * frame. EIE and the interrupt priority are not changed.
 *
 * If entering the handler fails (its gate is not present or not mapped, or
 * the interrupt stack overflows), that is a double fault: the CPU halts, left
 * as it was at the original trap.
 */
static unsigned trap_number(trap_reason_t reason)
{
    switch (reason) {
    case TRAP_BUS_ERROR:              return 0;
    case TRAP_DIRECTORY_NOT_PRESENT:  return 1;
    case TRAP_PAGE_NOT_PRESENT:       return 2;
    case TRAP_SUPERVISOR_ONLY:        return 3;
    case TRAP_READ_ONLY:              return 4;
    case TRAP_NO_EXECUTE:             return 5;
    case TRAP_ILLEGAL_INSTRUCTION:    return 6;
    case TRAP_PRIVILEGED_INSTRUCTION: return 7;
    case TRAP_TYPE_ERROR:             return 8;
    case TRAP_CALL_GATE_NOT_PRESENT:  return 9;
    case TRAP_FLOATING_POINT:         return 10;
    case TRAP_DIVIDE_BY_ZERO:         return 11;
    case TRAP_INVALID_DECIMAL:        return 12;
    case TRAP_SLICE_BOUNDS:           return 13;
    case TRAP_NONE:                   break;
    }
    return 0;
}

/*
 * A failure while entering a handler is a double fault. The CPU halts, with
 * its state as it was when the original trap or interrupt happened; on a
 * multiprocessor another CPU can recover it.
 */
static cpu_step_result_t double_fault(cpu_t *cpu, trap_t entry_trap, const char *what)
{
    char address_text[16];
    format_code_address(cpu_get_code_address(cpu), address_text, sizeof address_text);
    fprintf(stderr, "\ncpu%d: double fault: %s at %06X while entering the handler for %s; cpu%d halted at %s\n",
            cpu->cpu_id, trap_reason_name(entry_trap.reason), entry_trap.faulting_address, what,
            cpu->cpu_id, address_text);
    return STEP_HALTED;
}

/* Find handler gate 2048 + `offset` and enter it. */
static bool enter_handler(cpu_t *cpu, unsigned offset, const word_t *information, int new_priority,
                          trap_t *entry_trap)
{
    uint8_t procedure_selector;
    word_t procedure_counter;
    if (!read_call_gate(cpu, CALL_GATE_FIRST_PRIVILEGED + offset, false, &procedure_selector, &procedure_counter,
                        entry_trap)) {
        return false;
    }
    return enter_privileged(cpu, procedure_selector, procedure_counter, information, 2, TAG_DOUBLE_WORD,
                            new_priority, entry_trap);
}

cpu_step_result_t isa_take_trap(cpu_t *cpu, trap_t trap)
{
    /* Precise traps: back up to the start of the instruction. */
    cpu_set_code_address(cpu, trap.instruction_address);

    word_t faulting_address[2];
    faulting_address[0] = low_word_of(trap.faulting_address);
    faulting_address[1] = high_word_of(trap.faulting_address);

    trap_t entry_trap;
    if (enter_handler(cpu, trap_number(trap.reason), faulting_address, -1, &entry_trap)) {
        return STEP_CONTINUE;
    }

    char what[96];
    snprintf(what, sizeof what, "trap %u (%s at address %06X)", trap_number(trap.reason),
             trap_reason_name(trap.reason), trap.faulting_address);
    return double_fault(cpu, entry_trap, what);
}

/*
 * A hardware interrupt is taken between instructions (a long instruction
 * saves its progress first: see save_restart_index()): device vector v selects
 * handler gate 2048 + v (v below 2048). The information pushed is a double
 * word: the vector in the low word and the level in the high word. The CPU's
 * priority becomes the interrupt's level; EIE is not changed.
 */
cpu_step_result_t isa_take_interrupt(cpu_t *cpu, int level, word_t vector)
{
    word_t information[2];
    information[0] = vector;
    information[1] = (word_t)level;

    trap_t entry_trap;
    if (enter_handler(cpu, vector & 0x7FFu, information, level, &entry_trap)) {
        return STEP_CONTINUE;
    }

    char what[64];
    snprintf(what, sizeof what, "the interrupt at level %d (vector %04X)", level, vector);
    return double_fault(cpu, entry_trap, what);
}
