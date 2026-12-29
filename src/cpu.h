/*
 * cpu.h - Processor state, the instruction cycle and CPU threads.
 *
 * Registers
 * ---------
 *   PC, CSEL   Program counter (16 bits) and code selector (8 bits). CSEL:PC
 *              is the virtual address of the word holding the next
 *              instruction syllable; the CB bit of the PSW picks the byte.
 *   SP, FP     Stack pointer and frame pointer (16 bits each).
 *   SSEL       Stack selector (8 bits): SSEL:SP and SSEL:FP are the virtual
 *              addresses used for stack- and frame-relative addressing.
 *   IX, ISEL   Index (16 bits) and index selector (8 bits). Index
 *              arithmetic treats ISEL:IX as one 24-bit register.
 *   PSW        Program status word (see the PSW_ constants below).
 *   PDR        Page directory register: physical page number (12 bits) of
 *              the page directory.
 *   ISSEL:ISP  Interrupt stack (privileged): where traps, interrupts and
 *              privileged calls start their stack when PSW.IST is clear.
 *   CGTR       Call gate table register (privileged): virtual page number
 *              (16 bits) of the call gate table; see isa.c (CALLF).
 *   MCR        Floating-point math control register (unprivileged; see the
 *              MCR_ constants below).
 *
 * SP and FP wrap around at 16 bits without changing SSEL. PC does not wrap:
 * stepping past PC FFFF carries into CSEL, and so do relative branch
 * targets, so CSEL:PC acts as one 24-bit address (as ISEL:IX does for index
 * arithmetic).
 *
 * Code is a sequence of 8-bit syllables. Within a word they are big-endian:
 * CB = 0 selects bits 0-7 (the high byte) and CB = 1 bits 8-15 (the low byte).
 */
#ifndef CPU_H
#define CPU_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

#include "acr200.h"

/* ---- Program status word, bits numbered from the MSB ---- */
#define PSW_PRIORITY_SHIFT     12     /* bits 0-3: interrupt priority (bits 4-5 reserved) */
#define PSW_PRIORITY_MASK      0xF000u
#define PSW_IN_PROGRESS        WORD_BIT(6)  /* IP: a long instruction is part way through */
#define PSW_SUPERVISOR         WORD_BIT(8)  /* SVE: supervisor mode */
#define PSW_INTERRUPT_ENABLE   WORD_BIT(9)  /* EIE: external interrupt enable */
#define PSW_VIRTUAL_MEMORY     WORD_BIT(10) /* VME: virtual memory enable */
#define PSW_INTERRUPT_STACK    WORD_BIT(7)  /* IST: running on the interrupt stack */
#define PSW_CODE_BYTE          WORD_BIT(11) /* CB: code byte select */
#define PSW_NEGATIVE           WORD_BIT(12) /* N */
#define PSW_ZERO               WORD_BIT(13) /* Z */
#define PSW_OVERFLOW           WORD_BIT(14) /* V: signed overflow */
#define PSW_CARRY              WORD_BIT(15) /* C: carry out */

#define PDR_PHYSICAL_PAGE_MASK 0x0FFFu

/* ---- Math control register, bits numbered from the MSB ---- */
/* Bits 0-5 are reserved. */
#define MCR_MASK_INVALID         WORD_BIT(6)  /* IV: invalid operation */
#define MCR_MASK_DIVIDE_BY_ZERO  WORD_BIT(7)  /* DZ */
#define MCR_MASK_OVERFLOW        WORD_BIT(8)  /* OV */
#define MCR_MASK_UNDERFLOW       WORD_BIT(9)  /* UN */
#define MCR_MASK_INEXACT         WORD_BIT(10) /* IN */
#define MCR_ROUNDING_MODE_SHIFT  3            /* bits 11-12: rounding mode select */
#define MCR_ROUNDING_MODE_MASK   (WORD_BIT(11) | WORD_BIT(12))
#define MCR_LAST_EXCEPTION_SHIFT 0            /* bits 13-15: last exception detected */
#define MCR_LAST_EXCEPTION_MASK  (WORD_BIT(13) | WORD_BIT(14) | WORD_BIT(15))
#define MCR_ALL_EXCEPTIONS_MASKED (MCR_MASK_INVALID | MCR_MASK_DIVIDE_BY_ZERO | MCR_MASK_OVERFLOW | \
                                   MCR_MASK_UNDERFLOW | MCR_MASK_INEXACT)

/* A mask bit set to 1 masks (suppresses the trap for) its exception. */

/* Rounding mode select values (x87 encoding). */
#define MCR_ROUND_NEAREST_EVEN 0
#define MCR_ROUND_DOWN         1 /* toward minus infinity */
#define MCR_ROUND_UP           2 /* toward plus infinity */
#define MCR_ROUND_TOWARD_ZERO  3

/* Last exception detected codes. When one operation raises several, the
   first in this list is recorded. */
#define MCR_EXCEPTION_NONE           0
#define MCR_EXCEPTION_INVALID        1
#define MCR_EXCEPTION_DIVIDE_BY_ZERO 2
#define MCR_EXCEPTION_OVERFLOW       3
#define MCR_EXCEPTION_UNDERFLOW      4
#define MCR_EXCEPTION_INEXACT        5

/*
 * A code address names one syllable: the 24-bit virtual word address
 * CSEL:PC, shifted left one bit, with CB as the lowest bit.
 */
typedef uint32_t code_address_t;

static inline code_address_t make_code_address(uint8_t code_selector, word_t program_counter, unsigned code_byte)
{
    uint32_t word_address = ((uint32_t)code_selector << 16) | program_counter;
    return (word_address << 1) | (code_byte & 1u);
}

typedef enum {
    CPU_STOPPED, /* machine is stopped; this CPU runs when it starts */
    CPU_RUNNING, /* executing instructions in its thread */
    CPU_HALTED,  /* executed HALT, or a secondary CPU not yet started */
} cpu_run_state_t;

typedef enum {
    ACCESS_READ,
    ACCESS_WRITE,
    ACCESS_EXECUTE,
} access_type_t;

/* How the address of each later word of a multi-word value is formed. */
typedef enum {
    WRAP_AT_16_BITS, /* offset wraps within its selector (stack, frame) */
    WRAP_AT_24_BITS, /* full 24-bit address arithmetic (e.g. ISEL:IX, code) */
} address_wrap_t;

typedef enum {
    TRAP_NONE,
    TRAP_BUS_ERROR,              /* nonexistent memory or device register */
    TRAP_DIRECTORY_NOT_PRESENT,  /* page directory entry not present */
    TRAP_PAGE_NOT_PRESENT,       /* page table entry not present */
    TRAP_SUPERVISOR_ONLY,        /* user-mode access to a supervisor page */
    TRAP_READ_ONLY,              /* write to a read-only page */
    TRAP_NO_EXECUTE,             /* instruction fetch from a no-execute page */
    TRAP_ILLEGAL_INSTRUCTION,
    TRAP_PRIVILEGED_INSTRUCTION, /* supervisor-only instruction in user mode */
    TRAP_TYPE_ERROR,             /* instruction got operands of incompatible types */
    TRAP_CALL_GATE_NOT_PRESENT,  /* a gate entry not present, or (for CALLF) not callable */
    TRAP_FLOATING_POINT,         /* an unmasked floating-point exception */
    TRAP_DIVIDE_BY_ZERO,         /* integer or BCD DIV or RMD by zero */
    TRAP_INVALID_DECIMAL,        /* a BCD number has a bad digit or sign, or a move, FILL or PUTC a bad operand digit */
    TRAP_SLICE_BOUNDS,           /* a slice length out of range, a MOVC source longer than its destination, GETC or PUTC on an empty slice, or TAKE or DROP of too much */
} trap_reason_t;

typedef struct {
    trap_reason_t reason;
    virtual_address_t faulting_address;  /* address being accessed */
    code_address_t instruction_address;  /* first syllable of the instruction that trapped */
} trap_t;

/* What happened when the CPU tried to execute one instruction. */
typedef enum {
    STEP_CONTINUE,   /* carry on with the next instruction */
    STEP_HALTED,     /* the CPU halted */
    STEP_BREAKPOINT, /* PC is at a breakpoint; nothing was executed */
    STEP_STOP,       /* stop the machine; the reason has been recorded */
} cpu_step_result_t;

#define TLB_ENTRY_COUNT 64

typedef struct {
    bool valid;
    uint16_t virtual_page_number; /* directory index and page index together */
    word_t page_table_entry;
} tlb_entry_t;

typedef struct cpu {
    int cpu_id;

    /* ---- Architectural registers ---- */
    word_t program_counter;      /* PC */
    uint8_t code_selector;       /* CSEL */
    word_t stack_pointer;        /* SP: address of the top item; the stack grows downward */
    word_t frame_pointer;        /* FP */
    uint8_t stack_selector;      /* SSEL */
    word_t index;                /* IX */
    uint8_t index_selector;      /* ISEL */
    _Atomic word_t program_status_word; /* PSW; other CPUs read it for interrupt routing */
    word_t page_directory_register;     /* PDR */
    word_t math_control;                /* MCR */
    word_t call_gate_table_page;        /* CGTR */
    word_t interrupt_stack_pointer;     /* ISP */
    uint8_t interrupt_stack_selector;   /* ISSEL */
    void *current_task_context;  /* placeholder for hardware multitasking */

    /* ---- Emulator state ---- */
    tlb_entry_t tlb[TLB_ENTRY_COUNT];
    code_address_t instruction_address; /* first syllable of the instruction being executed */
    atomic_int run_state;               /* a cpu_run_state_t */
    pthread_t thread;
    bool thread_started;
    bool skip_breakpoint_once;          /* lets "go" continue from a breakpoint */
    uint64_t instruction_count;
} cpu_t;

void cpu_initialize(cpu_t *cpu, int cpu_id);
void cpu_reset(cpu_t *cpu);

/* Execute one instruction (or take one interrupt). */
cpu_step_result_t cpu_step(cpu_t *cpu, bool check_breakpoints);

/* Thread body: runs instructions until the machine is asked to stop. */
void *cpu_thread_main(void *argument);

/* ---- Registers ---- */

/*
 * The PSW accessors are inline: every instruction reads PSW flags many times
 * (fetching syllables, translating addresses, checking for interrupts).
 */
static inline word_t cpu_get_psw(cpu_t *cpu)
{
    return atomic_load_explicit(&cpu->program_status_word, memory_order_relaxed);
}

static inline void cpu_set_psw(cpu_t *cpu, word_t psw)
{
    atomic_store_explicit(&cpu->program_status_word, psw, memory_order_relaxed);
}

static inline bool cpu_psw_flag(cpu_t *cpu, word_t flag_mask)
{
    return (cpu_get_psw(cpu) & flag_mask) != 0;
}

static inline void cpu_set_psw_flag(cpu_t *cpu, word_t flag_mask, bool set)
{
    word_t psw = cpu_get_psw(cpu);
    if (set) {
        psw |= flag_mask;
    } else {
        psw &= (word_t)~flag_mask;
    }
    cpu_set_psw(cpu, psw);
}

/* Interrupt priority, 0-15, from PSW bits 0-3. */
static inline int cpu_get_priority(cpu_t *cpu)
{
    return (cpu_get_psw(cpu) & PSW_PRIORITY_MASK) >> PSW_PRIORITY_SHIFT;
}

static inline void cpu_set_priority(cpu_t *cpu, int priority)
{
    word_t psw = cpu_get_psw(cpu) & (word_t)~PSW_PRIORITY_MASK;
    psw |= (word_t)((priority << PSW_PRIORITY_SHIFT) & PSW_PRIORITY_MASK);
    cpu_set_psw(cpu, psw);
}

code_address_t cpu_get_code_address(cpu_t *cpu);
void cpu_set_code_address(cpu_t *cpu, code_address_t address);

/* ISEL:IX as one 24-bit value. */
virtual_address_t cpu_get_index_address(cpu_t *cpu);
void cpu_set_index_address(cpu_t *cpu, virtual_address_t address);

/* Fetch the next instruction syllable at CSEL:PC/CB and advance past it. */
bool cpu_fetch_syllable(cpu_t *cpu, uint8_t *syllable, trap_t *trap);

/* ---- Memory access through the MMU ----
 * On failure these return false and fill in *trap; the caller decides
 * whether to take the trap.
 */
bool cpu_read_memory(cpu_t *cpu, virtual_address_t address, access_type_t access,
                     tagged_word_t *value, trap_t *trap);
bool cpu_write_memory(cpu_t *cpu, virtual_address_t address, tagged_word_t value, trap_t *trap);

/*
 * Store a value of `word_count` words (least significant first) at `address`,
 * overwriting the tags: the first word gets `type_tag`, the rest TAG_INVALID.
 * `wrap` says how the addresses of the later words are formed.
 * All or nothing: if any word would fault, nothing is written. Not atomic
 * between CPUs: another CPU may see some new words and some old ones.
 */
bool cpu_store_value(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                     const word_t *words, unsigned word_count, word_tag_t type_tag, trap_t *trap);

/* Store two values, the second right after the first (at a higher address).
   All or nothing for both together, like cpu_store_value(). */
bool cpu_store_value_pair(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                          const word_t *first_words, unsigned first_size, word_tag_t first_tag,
                          const word_t *second_words, unsigned second_size, word_tag_t second_tag, trap_t *trap);

/*
 * Store `word_count` separate words at `address`, each tagged TAG_WORD. All or
 * nothing, like cpu_store_value().
 */
bool cpu_store_separate_words(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                              const word_t *words, unsigned word_count, trap_t *trap);

/*
 * Replace only the bits set in `masks` in `word_count` words from `address`,
 * tagging each word TAG_WORD. All or nothing, like cpu_store_value(). A word
 * that is only partly replaced is updated atomically, so another CPU's
 * change to the rest of it is not lost (except in the I/O page).
 */
bool cpu_store_masked_words(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                            const word_t *words, const word_t *masks, unsigned word_count, trap_t *trap);

/* Read `word_count` words starting at `address`, ignoring their tags.
   Nothing is changed if any word faults. */
bool cpu_load_words(cpu_t *cpu, virtual_address_t address, address_wrap_t wrap,
                    word_t *words, unsigned word_count, trap_t *trap);

/*
 * Push a value onto the stack at SSEL:SP. The stack grows downward with SP
 * pointing at the top item, and SP wraps at 16 bits. The value's tagged
 * first word ends up on top, at the new SP. There is no stack limit
 * register: overflow shows up as a page fault, in which case nothing is
 * written and SP is unchanged.
 */
bool cpu_push_value(cpu_t *cpu, const word_t *words, unsigned word_count,
                    word_tag_t type_tag, trap_t *trap);

/* Longest value the stack helpers handle: an interrupt record. */
#define MAXIMUM_STACK_VALUE_WORDS 6

/*
 * The stack helpers below find the top value's type from the tag of the
 * word at SSEL:SP; the type decides how many words the value has. Checking
 * that the type suits the instruction is the caller's job.
 *
 * A reserved or invalid tag on top raises a type error. If
 * anything faults, the trap is reported and SP is unchanged.
 */

/* Type and size of the value that starts `offset` words above SP (0 = the
   top item), reading only its first word. */
bool cpu_stack_value_type(cpu_t *cpu, unsigned offset, word_tag_t *type_tag,
                          unsigned *word_count, trap_t *trap);

/* SSEL:(SP + offset), with the offset wrapping at 16 bits. */
virtual_address_t cpu_stack_address(cpu_t *cpu, unsigned offset);

/* Read the value that starts `offset` words above SP (0 = the top item).
   `words` is MAXIMUM_STACK_VALUE_WORDS long and receives the value least
   significant word first. */
bool cpu_read_stack_value(cpu_t *cpu, unsigned offset, word_t *words, unsigned *word_count,
                          word_tag_t *type_tag, trap_t *trap);

/* Read the top value without removing it. */
bool cpu_read_top_value(cpu_t *cpu, word_t *words, unsigned *word_count,
                        word_tag_t *type_tag, trap_t *trap);

/* Read the top value and remove it. */
bool cpu_pop_value(cpu_t *cpu, word_t *words, unsigned *word_count,
                   word_tag_t *type_tag, trap_t *trap);

/* Remove the top value without reading the words after its first. */
bool cpu_drop_value(cpu_t *cpu, trap_t *trap);

/* Exchange the top two values, which may differ in size. SP does not change.
   All or nothing: if anything faults, the stack is unchanged. */
bool cpu_swap_top_values(cpu_t *cpu, trap_t *trap);

/* Push copies of the top two values, keeping their order, so the stack goes
   from [top, second, ...] to [top, second, top, second, ...]. The values may
   differ in size. All or nothing: if anything faults, the stack is unchanged. */
bool cpu_copy_top_pair(cpu_t *cpu, trap_t *trap);

bool cpu_compare_and_swap_memory(cpu_t *cpu, virtual_address_t address,
                                 tagged_word_t expected, tagged_word_t desired,
                                 tagged_word_t *previous_value, bool *swapped, trap_t *trap);

cpu_run_state_t cpu_get_run_state(cpu_t *cpu);
void cpu_set_run_state(cpu_t *cpu, cpu_run_state_t state);

const char *cpu_run_state_name(cpu_run_state_t state);
const char *trap_reason_name(trap_reason_t reason);

/* Write a code address as "CC:PPPP.B" into `buffer` (at least 12 bytes). */
void format_code_address(code_address_t address, char *buffer, size_t buffer_size);

#endif /* CPU_H */
