# ACR 200 architecture

This document describes the ACR 200 architecture as defined so far, and
as implemented by the emulator in this repository. Items marked
**not yet defined** are open design questions.

## Contents

1. [Conventions](#1-conventions)
2. [Memory](#2-memory)
3. [Registers](#3-registers)
4. [Data types and tags](#4-data-types-and-tags)
5. [The stack](#5-the-stack)
6. [Procedure calls](#6-procedure-calls)
7. [Traps and interrupts](#7-traps-and-interrupts)
8. [Floating point](#8-floating-point)
9. [Interrupts and multiprocessing](#9-interrupts-and-multiprocessing)
10. [Instruction set](#10-instruction-set)
11. [Not yet defined](#11-not-yet-defined)

---

## 1. Conventions

- **Word**: 16 bits. Memory is word-addressed.
- **Bit numbering**: bits are numbered from the most significant end. Bit 0
  of a word is the MSB (`8000`) and bit 15 is the LSB (`0001`).
- **Multi-word values** are little-endian with respect to words: the least
  significant word is at the lowest address.
- **Code syllables** are big-endian within a word: the first syllable is
  bits 0-7 (the high byte), the second is bits 8-15 (the low byte).
- **Numbers**: addresses, register contents, opcodes and other syllables are
  hexadecimal. Counts, sizes, displacements, gate numbers and trap numbers
  are decimal. Where an example could be read either way, its syllables show
  the value.
- **Privileged** instructions raise trap 7 in user mode, before anything else
  is checked.

## 2. Memory

### Physical memory

- 20-bit physical addresses: 1M words.
- The top 4K words, `FF000`-`FFFFF`, are the **I/O page**: device
  registers (memory-mapped I/O). RAM can fill everything below it.
- Every word carries a 4-bit **tag** in addition to its 16-bit value (see
  [section 4](#4-data-types-and-tags)).
- Devices access RAM directly by DMA. DMA never reaches the I/O page, and
  words written by DMA are tagged 0 (word).

### Virtual memory

Virtual addresses are 24 bits. Paging is enabled by the VME bit of the PSW;
with VME clear, virtual addresses are physical and must fit in 20 bits.

| Bits (from the MSB) | Meaning |
|---|---|
| 0-7 | Index into the page directory |
| 8-15 | Index into the page table |
| 16-23 | Word within the 256-word page |

Translation has two levels. The **PDR** register holds the physical page
number of the page directory, which is one page of 256 entries. Each
present directory entry points to a page table, also one page of 256
entries.

**Page table entry** (directory entries use only Present and the page
number):

| Bit | Name | Meaning |
|---|---|---|
| 0 | P | Present |
| 1 | S | Supervisor-only: user-mode access faults |
| 2 | R | Read-only: writes fault, in supervisor mode too |
| 3 | X | No-execute: instruction fetches fault |
| 4-15 | | Physical page number (12 bits) |

Each CPU caches translations in a TLB. The TLB is not kept coherent with
memory: software must flush it after changing page tables. POPPD flushes the
whole TLB, even if it leaves PDR as it was, and FLSHPG invalidates the entry
for one page. Apart from a reset, nothing else flushes anything: entering or
leaving a handler does not, and neither does changing VME, so translations
cached before virtual memory was turned off are used again once it is back
on. Both instructions affect only the CPU that executes them.

Two changes need no flush: access rights are checked against the current mode
on every access, so a change of privilege does not make an entry stale; and
an entry that is not present is never cached, so a missing page can simply be
mapped.

## 3. Registers

| Register | Width | Description |
|---|---|---|
| PC | 16 | Program counter: word offset of the next instruction syllable |
| CSEL | 8 | Code selector: CSEL:PC is the 24-bit virtual word address |
| SP | 16 | Stack pointer: address of the top item |
| FP | 16 | Frame pointer: address of the current activation or interrupt record |
| SSEL | 8 | Stack selector: SSEL:SP and SSEL:FP are virtual addresses |
| IX | 16 | Index register |
| ISEL | 8 | Index selector: ISEL:IX is one 24-bit register for index arithmetic |
| PSW | 16 | Program status word (user mode can read and write only N, Z, V and C) |
| MCR | 16 | Math control register (floating point; unprivileged) |
| PDR | 12 | Page directory register: physical page number of the page directory (privileged) |
| CGTR | 16 | Call gate table register: virtual page number of the call gate table (privileged) |
| ISP | 16 | Interrupt stack pointer (privileged, one per CPU) |
| ISSEL | 8 | Interrupt stack selector: ISSEL:ISP is where traps, interrupts and privileged calls start their stack (privileged, one per CPU) |

Besides the calls, jumps, returns and stack operations that change them as a
side effect, these registers have instructions of their own:

- SP: [ADDS and ADDSD](#stack-pointer-adjustment-adds-addsd). LDA with a
  displacement of 0 reads SSEL:SP or SSEL:FP. There is no instruction yet to
  load SP, FP or SSEL directly.
- IX, ISEL: [POPX to PSHXS](#index-register-popx-popxs-pshx-pshxl-pshxs).
- MCR: [POPMC to ANDMC](#math-control-register-popmc-pshmc-ormc-andmc).
- PSW: [POPSW to ANDSW](#program-status-word-popsw-pshsw-orsw-andsw).
- PDR, CGTR, ISP, ISSEL: [POPPD to PSHISPS](#control-registers-poppd-to-pshisps).

**Address arithmetic**

- SP and FP wrap around at 16 bits without changing SSEL.
- CSEL:PC acts as one 24-bit address: stepping past PC `FFFF` carries into
  CSEL, and so do relative branch targets. `FF:FFFF` wraps to `00:0000`.
- ISEL:IX acts as one 24-bit register for index arithmetic.

**Code addresses**: CSEL:PC names a word and the PSW's CB bit picks the
syllable. Relative branches can target any syllable; absolute jumps and
procedure calls must be word-aligned. The emulator's console writes code
addresses as `CSEL:PC.CB`, for example `01:0300.1`.

### PSW

| Bits | Name | Meaning |
|---|---|---|
| 0-3 | | Interrupt priority, 0-15 |
| 4-5 | | Reserved |
| 6 | IP | In progress: a [long instruction](#long-instructions) is part way through |
| 7 | IST | On the interrupt stack |
| 8 | SVE | Supervisor mode |
| 9 | EIE | External interrupt enable |
| 10 | VME | Virtual memory enable |
| 11 | CB | Code byte select |
| 12 | N | Result negative |
| 13 | Z | Result zero |
| 14 | V | Signed overflow |
| 15 | C | Carry out |

### MCR

| Bits | Name | Meaning |
|---|---|---|
| 0-5 | | Reserved |
| 6 | IV | Invalid operation mask |
| 7 | DZ | Divide-by-zero mask |
| 8 | OV | Overflow mask |
| 9 | UN | Underflow mask |
| 10 | IN | Inexact mask |
| 11-12 | | Rounding mode: 0 nearest-even, 1 toward −∞, 2 toward +∞, 3 toward zero |
| 13-15 | | Last exception detected: 0 none, 1 IV, 2 DZ, 3 OV, 4 UN, 5 IN |

A mask bit set to 1 masks its exception (no trap). See
[section 8](#8-floating-point).

### Reset state

- PSW = `0180`: supervisor mode, on the interrupt stack (IST set), external
  interrupts disabled, virtual memory off, priority 0.
- MCR = `03E0`: all floating-point exceptions masked, round to nearest.
- Every other register is 0, so execution starts at `00:0000` syllable 0.
  The stack in use, SSEL:SP, starts at `00:0000`, so the first push goes to
  `00:FFFF`. ISSEL:ISP is `00:0000` too; software must set it before it
  first leaves the interrupt stack (see [Starting up](#starting-up)).
- CPU 0 runs; the other CPUs stay halted (starting them is **not yet
  defined**).

## 4. Data types and tags

Every word has a 4-bit tag. A value's type is the tag of its first word;
the following words of a multi-word value are tagged 15 (invalid).

| Tag | Type | Words | Format |
|---|---|---|---|
| 0 | Word or near pointer | 1 | 16-bit integer |
| 1 | Double word or far pointer | 2 | 32-bit integer; as a far pointer, a 24-bit address with the top 8 bits ignored |
| 2 | float32 | 2 | IEEE 754 binary32 |
| 3 | float64 | 4 | IEEE 754 binary64 |
| 4 | float80 | 5 | 80-bit extended, x87 layout: words 0-3 the 64-bit significand (explicit integer bit), word 4 sign and exponent |
| 5 | Character string slice | 3 | Pointer to a string of 8-bit characters; see [below](#character-slices) |
| 6 | Packed BCD slice | 2 | Pointer to a signed packed decimal number; see [below](#packed-bcd-slices) |
| 7 | Activation record | 3 | See [section 6](#activation-records) |
| 8 | Interrupt record | 6 | See [section 7](#interrupt-records) |
| 9-14 | Reserved | | |
| 15 | Invalid | | Also marks the later words of a multi-word value |

**When tags matter**

- Tags only matter when values are pushed to or popped from the stack.
  Memory, the MMU, devices and DMA never check them.
- A store (ST) overwrites the tags of the words it writes with the stored
  value's type (type tag on the first word, 15 on the rest).
- A load (LD) ignores the tags in memory: the instruction says which type
  to read, and the value is pushed with that type. Memory tags cannot be
  trusted, because words written from outside the CPU are tagged 0: by DMA,
  by the console's `load`, `loadb` and `loads`, and by its `deposit` unless
  it is given a `tag=`.

**Pointers**

- A **near pointer** is a word. It is an offset relative to ISEL, so it
  names ISEL:pointer. Changing ISEL, as [POPX](#index-register-popx-popxs-pshx-pshxl-pshxs)
  does with a far pointer, changes what every near pointer names.
- A **far pointer** is a double word holding a 24-bit address; its top 8
  bits are ignored (LDA writes them as 0). Like every double word, it is
  stored least significant word first, so on the stack the offset is on
  top, at SP, and the word below holds the selector in its low byte.

### Character slices

A character slice points to a string of 8-bit characters in memory:

| Word | Bits | Contents |
|---|---|---|
| 0 | 0-15 | Base address, low 16 bits |
| 1 | 0-5 | Reserved (ignored) |
| 1 | 6 | Base character: which byte of the base word is the first character |
| 1 | 7 | Reserved (ignored) |
| 1 | 8-15 | Base address, selector |
| 2 | 0-15 | Length in characters, 0-65535 |

- Bytes are numbered from the most significant end: byte 0 is bits 0-7 of
  the word, byte 1 is bits 8-15.
- A string runs on into the following words as a 24-bit address, carrying
  into the selector.
- Writing a character changes only its own byte. The word becomes tag 0, and
  is updated atomically, so another CPU's change to its other byte is not
  lost.
- [MKCS](#mkcs) makes a slice, [MOVC](#movc), [MOVCL](#movcl),
  [MOVCLP](#movclp), [MOVCR](#movcr) and [MOVCRP](#movcrp) copy a
  string, [ADD](#add) appends one to another, [FILL](#fill) fills one,
  [CMP](#cmp) compares two, and [GETC](#getc) and [PUTC](#putc) read and write
  one character at a time. [TAKE](#take) and [DROP](#drop) shorten a slice, and
  [SCAN](#scan) and [SEEK](#seek) look for a character.
- A slice is a pointer: copying it with CPY does not copy the string.

### Packed BCD slices

A BCD slice points to a signed packed decimal number in memory:

| Word | Bits | Contents |
|---|---|---|
| 0 | 0-15 | Base address, low 16 bits |
| 1 | 0 | Reserved (ignored) |
| 1 | 1-5 | Length in digits, 0-31, not counting the sign |
| 1 | 6-7 | Base digit: which nibble of the base word is the first digit |
| 1 | 8-15 | Base address, selector |

- Nibbles are numbered from the most significant end: nibble 0 is bits 0-3
  of the word, nibble 3 is bits 12-15.
- The number is its digits, most significant first, then **one sign
  nibble**: A, C, E and F are plus, B and D minus. Results are written with
  C or D, and a zero result is always plus. For example the word `123D`,
  with length 3 and base digit 0, is −123.
- A number runs on into the following words as a 24-bit address, carrying
  into the selector. It touches at most 9 words.
- Writing a number changes only its own nibbles. Every word it touches
  becomes tag 0. A word that is only partly written is updated atomically,
  so another CPU's change to its other nibbles is not lost; the number as a
  whole is not written atomically.
- A slice is a pointer: copying it with CPY does not copy the number.

### Type rules for arithmetic

- An instruction given incompatible types raises a **type error** trap.
- The only implicit conversions are:
  - In two-operand integer arithmetic, a source shorter than the
    destination is sign-extended (CVTLU zero-extends a word instead). A word
    added to a far pointer is therefore treated as signed.
  - A float source is promoted to the destination's float type.
- Narrowing (a source longer than the destination) is a type error. FMAD
  applies this to each step: the multiplier no wider than the
  multiplicand, the multiplicand no wider than the addend. The amount of a
  shift or rotate is not combined with the value, so it may be either
  width.
- A character slice combines only with another character slice, and only in
  CMP, ADD and the moves (MOVC, MOVCL, MOVCLP, MOVCR and MOVCRP).
- A BCD slice combines only with another BCD slice. CVTW, CVTL and CVTD
  convert between BCD and integers.
- Mixing integers and floats is a type error; converting between them
  needs an explicit conversion (CVTW, CVTWU, CVTL, CVTLU, CVTSF, CVTDF,
  CVTEF).

## 5. The stack

- The stack lives at SSEL:SP and grows downward (toward lower addresses).
- SP points at the top item: a push decrements SP, then writes.
- A multi-word value is pushed so its tagged first word is on top, at SP.
  A pop reads the top word's tag first to learn the value's type and size.
- **Stack overflow** is detected only by a page fault (for example from an
  unmapped guard page); there is no limit register.
- **All or nothing**: a store or push of a multi-word value checks that
  every word can be written before writing any. A faulting push writes
  nothing and leaves SP unchanged.
- Multi-word stores are **not atomic between CPUs**: another CPU may see
  some new words and some old ones. Shared data needs a lock built on
  compare-and-swap.
- Popping a value whose top word has a reserved (9-14) or invalid (15) tag
  is a type error.
- Only calls, returns, SPLTR, MKR and MKIR handle **activation and
  interrupt records**: every other instruction that takes an operand from the
  stack gives a type error on one. [SPLTR](#records-spltr-mkr-mkir) turns a
  record into separate words that they can handle, and MKR and MKIR turn the
  words back into a record.

## 6. Procedure calls

### Activation records

An activation record (tag 7) is three words, tagged word on top:

| Word | Contents |
|---|---|
| 0 | Return PC |
| 1 | Return FP: the base of the stack, or the previous activation record |
| 2 | Return control (below) |

Return control word:

| Bits | Name | Meaning |
|---|---|---|
| 0-6 | | Reserved |
| 7 | CB | Code byte to return to |
| 8-15 | | Return CSEL |

Every call records the caller's CSEL and every return restores it, so a
return comes back to the right place even if the procedure ran across a
64K boundary (PC carries into CSEL).

FP points at the current activation record, so a procedure's arguments are
just below it (at FP + 3 and up) and its locals above it. In a handler or a
procedure called through a privileged gate, FP points at an
[interrupt record](#interrupt-records) instead.

### Call gate table

Far calls go through the **call gate table**, whose virtual page number is
in CGTR. It is a sparse table of up to 4096 two-word entries, 128 per page;
entry *n* is at CGTR's page address + 2*n*.

| Word | Contents |
|---|---|
| 0 | PC of the procedure |
| 1 | Bits 0-5 reserved, bit 6 Present (P), bit 7 Callable (C), bits 8-15 CSEL of the procedure |

- CALLF may only target an entry whose **C** (Callable) bit is set, in
  either range. Traps and hardware interrupts enter their entries whether
  C is set or not, so an operating system leaves C clear on the entries of
  its trap and interrupt handlers: an application cannot then fake a trap
  or an interrupt by calling them.
- Entries **0-2047** are ordinary far calls.
- Entries **2048-4095** are privileged: calling through one enters
  supervisor mode on the interrupt stack, as a trap does (section 7). They
  should be kept in read-only pages (a software convention, not checked by
  hardware). Entries 2048 + *n* are also the handlers for trap *n* and
  interrupt vector *n*.
- Entries are read with the caller's own access rights, so user code can
  update unprivileged entries (for example to link another code segment on
  the fly). The table pages a user program calls through must therefore be
  readable in user mode.
- Supervisor code is protected by the Supervisor-only bit of the page table
  entries of its pages.

### CALLF imm12

1. Read gate entry imm12. A page fault occurs if the entry is not paged
   in; trap 9 (**call gate not present or not callable**) if its P or C
   bit is clear. The trap reports the entry's address, so its handler can
   read the entry to see which.
2. For an **ordinary** gate (0-2047): push an activation record (return to
   the syllable after the CALLF, the caller's FP and CSEL), set FP to point
   at it, and jump to the gate's CSEL:PC at syllable 0. The stack is not
   switched and privilege does not change.
3. For a **privileged** gate (2048-4095): enter the procedure as a trap
   does, with an interrupt record on the interrupt stack (see
   [section 7](#entering-a-handler)), but with no trap information. The
   caller's arguments and result slot stay on the caller's stack; see
   [system calls](#system-calls).

Flags are not changed. If anything traps, nothing is changed.

### CALLS

CALLS pops the call target and calls it:

- a **word** is the PC of a procedure in the current CSEL;
- a **double word** is a far address (its low 24 bits).

It then works like CALLF: the activation record takes the target's place on
the stack (returning to the syllable after the CALLS, with the caller's FP
and CSEL), FP points at it, and execution continues at the target, syllable
0. CALLS does not change privilege. Any other type as the target is a type
error. Flags are not changed; on any trap nothing is changed.

### Calling convention

Procedures return a value through a slot the caller reserves below the
arguments, as on the HP 3000:

1. The caller **reserves space for the result** by pushing a zero of the
   result's type (LDZW, LDZL, LDZSF, LDZDF or LDZEF).
2. The caller **pushes the arguments**.
3. The caller **calls** the procedure (CALLF or CALLS). FP then points at
   the activation record, the arguments are just above it in memory, and
   the result slot is above them:

   ```
   FP+0 .. FP+2      activation record
   FP+3 ..           arguments (the last one pushed is nearest FP)
   FP+3+argwords ..  the result slot
   ```

4. The procedure **stores its result** at SSEL:(FP + 3 + the number of
   argument words), for example with ST frame mode (opcode `04`).
5. It **returns with RETDL** imm8 = argument words − 1, which removes the
   arguments. The result is left on top of the stack, with the type the
   procedure stored.

For example, a procedure taking two word arguments and returning a float64:

```
caller:   D3          LDZDF       reserve the float64 result
          C0 00 07    LDCW 7      argument a
          C0 00 09    LDCW 9      argument b
          ...         CALLF/CALLS
                                  -> the float64 result is on top
callee:   20 04       LD word at FP+4 (a)
          CD          CVTDF
          04 05       ST at FP+5 (FP + 3 + 2 argument words)
          41 01       RETDL 1     remove the 2 argument words
```

A procedure without a result skips step 1, and one without arguments
returns with plain RET.

An argument can be a pointer, near or far. The procedure reads and writes what
it points to with [mode 5](#addressing-modes), which leaves the caller's
ISEL:IX alone. This one adds 1 to the second word of the structure whose
address it is given as a far pointer:

```
28 03 01    LDW (FP+3)+1    the word after the one the pointer names
82          INC
05 03 01    ST (FP+3)+1
41 01       RETDL 1         remove the pointer, 2 words
```

### System calls

A procedure called through a privileged gate runs on the interrupt stack,
so its caller's arguments and result slot are not above its own frame.
They are on the caller's stack, whose top is saved in the interrupt record
at FP+3 as a far pointer:

```
caller (user mode):  D0          LDZW         reserve a word result
                     C0 00 05    LDCW 5       the argument
                     F8 20       CALLF 2080   a privileged gate with P and C set
callee:              21 03       LDL  FP+3    the caller's SSEL:SP (far pointer)
                     18          LDW  via it  the argument
                     82          INC
                     21 03       LDL  FP+3
                     C0 00 01    LDCW 1
                     8A          ADD          far pointer to the result slot
                     03          ST via it
                     41 00       RETDL 0      back to the caller's stack, removing 1 argument word
```

(Gate 2080 is 2048 + `20`, which no trap and none of the standard device
vectors use: see [trap numbers](#trap-numbers) and the device vectors in
the README.)

RETDL through an interrupt record first restores the caller's stack, then
removes the arguments from it, leaving the result on top.

### RET and RETDL imm8

1. Set SP to FP, discarding anything above the current frame.
2. Pop the activation or interrupt record at FP (anything else there is a
   type error).
3. Through an **activation record**: load CSEL, PC, CB and FP from it.
4. Through an **interrupt record**: also restore the PSW and the old
   SSEL:SP, which returns to the interrupted stack and discards everything
   pushed since, including the trap or interrupt information. This is
   only allowed in supervisor mode; in user mode it is a privileged-
   instruction trap.
5. RETDL only: then remove imm8 + 1 more words (1 to 256), normally the
   caller's arguments. They are removed as raw words, without being read
   or tag-checked.

RET does not check the address it returns to: returning into a
supervisor-only page in user mode faults on the next instruction fetch. Flags
are not changed. On any trap, SP, FP and the stack are unchanged.

## 7. Traps and interrupts

### Behaviour

- Traps are **precise**: when an instruction traps, the code address goes
  back to its first syllable, and the instruction has changed nothing
  (registers, flags, stack and memory are as before it started). There are
  two exceptions: the MCR's last-exception field records why a
  floating-point operation trapped, and a page fault part way through a
  [long instruction](#long-instructions) sets PSW.IP and leaves a restart
  index on the stack (and, for the MOVC family, the characters already
  written).
- Trap *n* enters the handler at gate **2048 + n**; a hardware interrupt
  with vector *v* enters the handler at gate **2048 + v**. Software can
  raise trap *n* with CALLF 2048 + *n* only if that gate's C bit is set. That
  is a privileged call, so it pushes no trap information and returns to the
  syllable after the CALLF.
- Handlers run in supervisor mode on the **interrupt stack**, and return
  with RET, which restores everything the interrupted code had: code
  address, FP, stack and the whole PSW (flags, priority, EIE, mode, IP).

### The interrupt stack

Each CPU has an **interrupt stack** for handlers, separate from the
stacks programs run on, as the HP 3000's Interrupt Control Stack was.

- **Where it is:** ISSEL:ISP (privileged registers, one pair per CPU) is
  the *base* of the interrupt stack, the address just above its first
  word: the stack grows down from there like any other. Entering and
  leaving handlers never changes ISSEL:ISP.
- **Who uses it:** traps, hardware interrupts and calls through
  privileged gates. Ordinary calls stay on the caller's stack.
- **PSW.IST** (bit 7) says whether the CPU is running on the interrupt
  stack:
  - entry with IST **clear** switches to the empty interrupt stack, at
    ISSEL:ISP, and sets IST;
  - entry with IST **set** (a trap inside a handler, or a higher-priority
    interrupt) pushes onto the current interrupt stack without switching;
  - RET through an interrupt record restores the saved PSW, so IST
    returns to what it was: clear again when the outermost handler
    returns to the interrupted program.
- **What it protects:** supervisor data never goes on a program's stack,
  and a stack overflow on a program's stack can be handled, because its
  handler runs on the interrupt stack.

The operating system must:

- set ISSEL:ISP on every CPU before first leaving the interrupt stack,
  since at reset it is `00:0000`;
- keep the interrupt stack's pages **resident, writable and
  supervisor-only**, and large enough for the deepest nesting it allows
  (each entry takes 8 words: a 6-word interrupt record and 2 words of
  information, or 6 for a privileged call). A fault while pushing onto it
  is a [double fault](#double-faults);
- not clear IST (with POPSW or ANDSW, for example) while running on the
  interrupt stack: the next entry would start again at ISSEL:ISP and
  overwrite the live frames.

How a task switch moves between interrupt-stack frames of different tasks
is part of hardware multitasking, which is **not yet defined**.

### Starting up

A CPU starts on the interrupt stack (IST set), as if inside a handler. A trap
or interrupt during start-up therefore pushes onto the stack in use, and
ISSEL:ISP is not used until something clears IST. CGTR and the gate must
still be ready, or a trap is a double fault.

To start the first program, build an interrupt record whose PSW has IST
clear, and return through it. RET uses the record at FP, and FP is set by a
call, so call the start-up procedure first, leaving 3 words so that the
6-word interrupt record can take the place of its 3-word activation record:

```
A1 7D             ADDSD -3
C0 00 04          LDCW 0004
42                CALLS            start-up continues at 00:0004
```

```
C0 00 40          LDCW 0040
A9                POPCGT           call gate table at virtual page 0040
C1 00 00 00 02    LDCL 00020000
AA                POPISP           the interrupt stack is below 02:0000
A1 06             ADDSD 6          discard the activation record and the 3 words
C0 00 00          LDCW 0           word 5: PSW: user mode, IST clear
C0 00 00          LDCW 0           word 4: SSEL
C0 80 00          LDCW 8000        word 3: SP
C0 00 03          LDCW 3           word 2: CB = 0, CSEL = 03
C0 00 00          LDCW 0           word 1: FP
C0 01 00          LDCW 0100        word 0: PC
C7                MKIR             the record is at FP
40                RET              continue at 03:0100 in user mode
```

### Interrupt records

An interrupt record (tag 8) is the activation record of a trap, a hardware
interrupt or a privileged call. Six words, tagged word on top:

| Word | Contents |
|---|---|
| 0 | Return PC |
| 1 | Return FP |
| 2 | Return control: CB (bit 7), return CSEL (bits 8-15); bits 0-6 reserved |
| 3 | Old SP |
| 4 | Old SSEL (low byte); words 3-4 together form a far pointer to the old stack top |
| 5 | PSW at the time of entry |

### Entering a handler

1. For a trap, go back to the first syllable of the trapping instruction.
   (An interrupt is taken between instructions.) A
   [long instruction](#long-instructions) that is part way through first
   pushes its restart index on the stack in use.
2. Choose the new stack: if PSW.IST is clear, the **interrupt stack**,
   starting at ISSEL:ISP; if the CPU is already on it (IST set), the
   current stack.
3. On the new stack, push the trap or interrupt **information** as a double
   word (not for privileged calls), then an **interrupt record** saving the
   current code address, FP, SSEL:SP and PSW.
4. Set FP to point at the record, set SVE and IST, clear IP, and for a
   hardware interrupt set the CPU's priority to the interrupt's level. EIE
   is not changed, so higher levels can still interrupt.
5. Continue at the gate's CSEL:PC, syllable 0.

The information is:

- for a trap: the faulting address (see [trap numbers](#trap-numbers));
- for a hardware interrupt: the vector in the low word, the level in the
  high word.

Stack on entry to a handler (lower addresses at the top):

```
FP ->  FP+0 .. FP+5   interrupt record  (tag 8)
       FP+6           information, low  (tag 1: double word)
       FP+7           information, high
       ...            the interrupt stack below (empty, or an outer handler)
```

To retry a trapping instruction (after mapping a missing page, for
example) or to resume an interrupted program, the handler returns with
**RET**. The information is discarded with the rest of the interrupt
stack frame. What else a handler does, such as ending the task, is up to
the operating system.

Because a trap from user mode switches stacks, a stack overflow on the
user's stack can be handled normally: its handler runs on the interrupt
stack.

### Long instructions

An instruction that can run for a long time does not hold off interrupts
until it is done, and does not start again after a page fault. These are
[CMP](#cmp), [ADD](#add), [MOVC](#movc), [MOVCL](#movcl), [MOVCLP](#movclp),
[MOVCR](#movcr) and [MOVCRP](#movcrp) of two strings, and [FILL](#fill),
[SCAN](#scan) and [SEEK](#seek) of one. **PSW.IP** (in progress, bit 6) is set
when it starts and cleared when it finishes.

If a page fault happens part way through, or an interrupt arrives from any
device that the CPU would take between instructions (EIE set and the level
above its priority):

1. The instruction pushes a **restart index**, a word, on the stack in use,
   on top of its operands. Its operands and the flags are unchanged.
2. The handler is entered as usual. The interrupt record holds the address
   of the instruction, SP pointing at the restart index, and a PSW with IP
   set. IP is clear in the handler, which can use long instructions itself.
3. RET restores IP with the rest of the PSW and executes the instruction
   again. Finding IP set, it pops the restart index and carries on from
   there.

- The stack needs a free word for the index. If the index cannot be pushed,
  that page fault is taken instead, with the stack and IP as they were when
  the instruction was executed.
- A handler that changes the return PC of a record with IP set must also
  clear IP in it and remove the index from the program's stack; otherwise
  the next long instruction takes itself for the interrupted one.
- User mode cannot see or change IP. In supervisor mode POPSW and ORSW can
  set it, which makes a long instruction that follows expect an index.

### Trap numbers

| n | Gate | Trap | Faulting address |
|---|---|---|---|
| 0 | 2048 | Bus error (nonexistent memory or device register) | The address accessed |
| 1 | 2049 | Page directory entry not present | The address accessed |
| 2 | 2050 | Page not present | The address accessed |
| 3 | 2051 | Supervisor-only page accessed in user mode | The address accessed |
| 4 | 2052 | Write to read-only page | The address accessed |
| 5 | 2053 | Instruction fetch from no-execute page | The address accessed |
| 6 | 2054 | Illegal instruction | The instruction's word |
| 7 | 2055 | Privileged instruction in user mode | The instruction's word |
| 8 | 2056 | Type error | The top of the stack; for SOBGTR and AOBLEQ the counter, for mode 5 of ST, LD and LDA a bad pointer, for RET and RETDL the word at FP |
| 9 | 2057 | Call gate not present, or not callable by CALLF | The gate entry |
| 10 | 2058 | Floating-point exception (unmasked) | The destination operand (the addend for FMAD); for an instruction with one operand, that operand |
| 11 | 2059 | Integer or BCD divide by zero (DIV, RMD) | The divisor on the stack (for BCD, its slice) |
| 12 | 2060 | Invalid decimal digit or sign | The word holding the bad nibble (for the padding of MOVCLP, MOVCRP and FILL, and the digit of PUTC, on the stack) |
| 13 | 2061 | Slice length out of range (MKCS, MKPS); source longer than the destination (MOVC); empty slice (GETC, PUTC); length greater than the slice's (TAKE, DROP) | The length operand; for MOVC the source slice on the stack; for GETC and PUTC the slice on the stack |

### Double faults

If entering a handler fails (its gate is not present or not mapped, or the
interrupt stack overflows), that is a double fault. The CPU **halts**, with
its state as it was when the original trap or interrupt happened (for a
long instruction part way through, with IP set and its restart index on the
stack). On
multiprocessor models another CPU will be able to recover it.

## 8. Floating point

- Formats: IEEE 754 binary32, binary64 and 80-bit extended (x87 layout).
  The emulator computes with Berkeley SoftFloat.
- Results are rounded as the MCR rounding mode says. float80 always rounds
  to the full 64-bit significand (there is no precision control).
- NaNs propagate x86-style; a signalling NaN operand is quieted and raises
  the invalid exception.
- Denormals are fully supported (no flush to zero). Underflow tininess is
  detected after rounding.
- **Exceptions**: when an operation raises exceptions, the first of IV, DZ,
  OV, UN, IN (in that order) is recorded in the MCR's last-exception field,
  masked or not; the field is left alone when nothing is raised, so
  software clears it (LDCW `FFF8`, ANDMC).
  - If every raised exception is masked, the IEEE default result is
    delivered.
  - If any raised exception is unmasked, trap 10 (floating-point
    exception) is taken before anything is written.
- Flags after a float operation: N set if the result is negative (never for
  a NaN), Z set if it is ±0, V and C cleared.
- **Exceptions to these rules:**
  - Conversions to an integer (CVTW, CVTWU, CVTL, CVTLU) always truncate
    toward zero, ignoring the MCR rounding mode, and raise no
    floating-point exception: a value that does not fit is saturated and
    reported in V (signed) or C (unsigned) instead.
  - CMP and TST compare instead of computing a result: N for less, Z for
    equal, V for unordered (a NaN), C cleared. Only a signalling NaN
    raises an exception (invalid).

## 9. Interrupts and multiprocessing

- 16 hardware interrupt priority levels, 0 (lowest) to 15 (highest).
  Devices request at levels 1-15.
- A CPU takes a request only while EIE is set, and only if the request's
  level is above the CPU's priority (PSW bits 0-3). Supervisor code changes
  both with [POPSW, ORSW and ANDSW](#program-status-word-popsw-pshsw-orsw-andsw).
- Among the running CPUs that could take a request, it goes to the one with
  the lowest priority; if several share that priority, to the one with the
  lowest CPU number.
- A device's interrupt **vector** *v* selects handler gate 2048 + *v*;
  entry is as for a trap ([section 7](#entering-a-handler)), and the CPU's
  priority becomes the interrupt's level until the handler returns.
- Interrupts are taken between instructions, and also part way through a
  [long instruction](#long-instructions).
- Taking an interrupt **acknowledges** it: the device's request is removed, and
  only one CPU gets it. There is no acknowledge instruction and nothing to write
  at the end of a handler; see [below](#servicing-a-device).
- Each CPU has its own interrupt stack (ISSEL:ISP).
- The atomic primitive for multiprocessor synchronisation is
  **compare-and-swap** on a word and its tag; its instruction is **not yet
  defined**.

### Servicing a device

Taking an interrupt removes the device's request, but not the reason for it. The
handler removes that through the device's registers:

| Device | Reason for the interrupt | Removed by |
|---|---|---|
| Terminal input | READY in register 0 | Reading the character from register 1 |
| Terminal output | READY in register 2 | Writing a character to register 3; READY returns, with a new request, once it is sent |
| Clock | TICK in register 0 | Writing 1 to TICK; the same write sets RUN and INTERRUPT_ENABLE, so it must keep them |
| Disk | DONE in register 0 | Starting another command |

Clearing the device's INTERRUPT_ENABLE also stops its requests, and withdraws
one that no CPU has taken yet. So does removing the reason.

If the reason is still there when the handler returns, the interrupt is **not**
taken again at once. A device decides whether to request one only at certain
times:

- **Terminal**: when a character arrives while input READY is clear, when output
  READY returns, when register 1 is read, when register 0 or 2 is written, and
  when register 3 is written while output READY is set. A character that
  arrives while input READY is set is lost and requests nothing, so a handler
  that does not read the character can leave input stuck.
- **Clock**: on every tick, even if TICK is still set, and when register 0 is
  written.
- **Disk**: when a transfer finishes, and when register 0 is written. DONE stays
  set after the interrupt, so writing INTERRUPT_ENABLE without a command requests
  another one.

A device has at most one request at a time. Terminal input and output share it,
and the vector, so a handler for both reads both status registers to see which
side is READY. With both interrupts enabled:

- If both sides become READY before the interrupt is taken, there is one
  interrupt.
- If one becomes READY while the handler is servicing the other, there is a new
  request. It is taken once the handler returns, unless the handler services
  that side too, which withdraws it.
- A handler may service only one side: the register access that does so also
  requests an interrupt for the other side if that is READY.
- With several CPUs, another CPU whose priority is lower than the terminal's
  level can take the new request before the first handler returns. It may then
  find neither side READY, and should just return.

## 10. Instruction set

Every instruction starts with a one-syllable opcode, and may start at
either syllable of a word. Inline operands follow the opcode directly, with
no alignment padding. An inline constant is a sequence of 16-bit words,
least significant word first, each word high byte first: for example
LDCL `12345678` is `C1 56 78 12 34`.

Flags are unchanged unless stated. Any undefined opcode raises the illegal
instruction trap.

| Opcode | Mnemonic | Operand | Operation |
|---|---|---|---|
| `00` | HLT | | Halt this CPU. Privileged |
| `01`-`07` | ST | mode, disp | Pop a value and store it; the low 3 bits select the addressing mode |
| `08`-`3F` | LDW, LDL, LDSF, LDDF, LDEF, LDCS, LDPS | mode, disp | Typed load (LD): `00mmmttt` (mode 1-7, type 0-6) |
| `40` | RET | | Return through the activation or interrupt record at FP ([section 6](#ret-and-retdl-imm8)) |
| `41` | RETDL | imm8 | RET, then remove imm8 + 1 more words |
| `42` | CALLS | | Pop a word or far pointer and call that procedure ([section 6](#calls)) |
| `43` | JMP | | Pop a word or far pointer and jump there |
| `48` | LDA | disp | Push the address SSEL:(SP + disp) as a far pointer |
| `49`-`4F` | LDA | mode, disp | Push the address an ST-format operand names, as a far pointer |
| `50` | BR | disp | Branch (relative, in syllables) |
| `51` | | | Reserved |
| `52`-`5D` | Bcc | disp | Conditional branches ([below](#branches)) |
| `5E` | SOBGTR | dispA, dispB | Subtract 1 from the counter at FP + dispA; branch dispB if the result > 0 |
| `5F` | AOBLEQ | dispA, dispB | Add 1 to the counter at FP + dispA; branch dispB if the result ≤ 0 |
| `60` | MKCS | | Pop a length and a pointer and push a character slice |
| `61` | MKPS | | Pop a length and a pointer and push a signed packed BCD slice |
| `62` | MOVC | | Copy the string or BCD number the top slice points to over that of the slice below |
| `63` | MOVCL | | MOVC of as much as fits; BCD digits are left-aligned. This and `64`-`66` set Z if what is copied fills the destination, V if the source is cut off |
| `64` | MOVCLP | | Pop a padding character or digit, then MOVCL and pad the rest of the destination |
| `65` | MOVCR | | MOVC of as much of the end of the source as fits, right-aligned |
| `66` | MOVCRP | | Pop a padding character or digit, then MOVCR and pad the rest of the destination |
| `67` | FILL | | Pop a character or digit and fill the string or BCD number the slice below points to with it |
| `68` | GETC | | Push the first character or digit the top slice points to, and move the slice past it; Z if it was the last |
| `69` | PUTC | | Pop a character or digit, write it over the first one the slice below points to, and move the slice past it; Z if it was the last |
| `6A` | TAKE | | Pop a length and cut the slice below to that many characters or digits |
| `6B` | DROP | | Pop a length and remove that many characters or digits from the start of the slice below |
| `6C` | SCAN | | Pop a word or double word and move the string slice below to the first character that is one of its bytes; if there is none, Z and an empty slice |
| `6D` | SEEK | | SCAN for the first character that is not one of the bytes |
| `80` | CPY | | Push a copy of the top item |
| `81` | DLT | | Delete the top item |
| `82` | INC | | Add 1 to the top item |
| `83` | DEC | | Subtract 1 from the top item |
| `84` | COM | | One's complement of the top item (float: negate and subtract 1) |
| `85` | NEG | | Negate the top item |
| `86` | TST | | Pop a number and set N if negative, Z if zero |
| `87` | CPYP | | Push copies of the top two items, keeping their order |
| `88` | DLTP | | Delete the top two items |
| `89` | SWP | | Swap the top two items (they may differ in size; SP is unchanged) |
| `8A` | ADD | | Pop the source and add it to the next item down; for strings, append it |
| `8B` | SUB | | Pop the source and subtract it from the next item down |
| `8C` | AND | | Pop the source and AND it into the next item down |
| `8D` | OR | | Pop the source and OR it into the next item down |
| `8E` | XOR | | Pop the source and XOR it into the next item down |
| `8F` | CMP | | Compare the next item down with the source; pop both, keep only the flags |
| `90` | MUL | | Pop the source and multiply the next item down by it |
| `91` | FMAD | | Multiply the top two items and add the product to the third; pop the top two |
| `92` | DIV | | Pop the divisor and divide the next item down by it |
| `93` | RMD | | Pop the divisor and replace the next item down with the remainder |
| `94` | ASHL | | Pop a signed shift amount and shift the next item down (left if positive, right if negative) |
| `95` | LSHL | | As ASHL, but a right shift fills with zeros |
| `96` | ROTL | | Pop a signed rotate amount and rotate the next item down (left if positive, right if negative) |
| `97` | ROTLC | | As ROTL, but through C: the value and C rotate together |
| `98` | POPMC | | Pop a word into MCR |
| `99` | PSHMC | | Push MCR as a word |
| `9A` | ORMC | | Pop a word and OR it into MCR |
| `9B` | ANDMC | | Pop a word and AND it into MCR |
| `9C` | POPSW | | Pop a word into PSW ([below](#program-status-word-popsw-pshsw-orsw-andsw)): in user mode, only N, Z, V and C |
| `9D` | PSHSW | | Push PSW as a word: in user mode, only N, Z, V and C |
| `9E` | ORSW | | Pop a word and OR it into PSW: in user mode, only N, Z, V and C |
| `9F` | ANDSW | | Pop a word and AND it into PSW: in user mode, only N, Z, V and C |
| `A0` | ADDS | | Pop a signed integer and add it to SP |
| `A1` | ADDSD | disp | Add a displacement to SP |
| `A2` | POPX | | Pop a word into IX, or a far pointer into ISEL:IX |
| `A3` | POPXS | | Pop a word into ISEL |
| `A4` | PSHX | | Push IX as a word |
| `A5` | PSHXL | | Push ISEL:IX as a far pointer |
| `A6` | PSHXS | | Push ISEL as a word |
| `A7` | FLSHPG | | Pop a near or far pointer and invalidate the TLB entry for its page. Privileged |
| `A8` | POPPD | | Pop a word into PDR. Privileged |
| `A9` | POPCGT | | Pop a word into CGTR. Privileged |
| `AA` | POPISP | | Pop a word into ISP, or a far pointer into ISSEL:ISP. Privileged |
| `AB` | POPISPS | | Pop a word into ISSEL. Privileged |
| `AC` | PSHPD | | Push PDR as a word. Privileged |
| `AD` | PSHCGT | | Push CGTR as a word. Privileged |
| `AE` | PSHISPL | | Push ISSEL:ISP as a far pointer. Privileged |
| `AF` | PSHISPS | | Push ISSEL as a word. Privileged |
| `C0` | LDCW | imm16 | Push a word constant |
| `C1` | LDCL | imm32 | Push a double word constant |
| `C2` | LDCSF | immF32 | Push a float32 constant |
| `C3` | LDCDF | immF64 | Push a float64 constant |
| `C4` | LDCEF | immF80 | Push a float80 constant (x87 layout) |
| `C5` | SPLTR | | Split the activation or interrupt record on top into its 3 or 6 words |
| `C6` | MKR | | Make an activation record of the top 3 words |
| `C7` | MKIR | | Make an interrupt record of the top 6 words. Privileged |
| `C8` | CVTW | | Convert the top item to a signed word; V if it doesn't fit |
| `C9` | CVTWU | | Convert the top item to an unsigned word; C if it doesn't fit |
| `CA` | CVTL | | Convert the top item to a signed double word; V if it doesn't fit |
| `CB` | CVTLU | | Convert the top item to an unsigned double word; C if it doesn't fit |
| `CC` | CVTSF | | Convert the top item to float32 |
| `CD` | CVTDF | | Convert the top item to float64 |
| `CE` | CVTEF | | Convert the top item to float80 |
| `CF` | CVTD | | Pop an integer and store it where the BCD slice below it points |
| `D0` | LDZW | | Push a zero word |
| `D1` | LDZL | | Push a zero double word |
| `D2` | LDZSF | | Push a float32 zero |
| `D3` | LDZDF | | Push a float64 zero |
| `D4` | LDZEF | | Push a float80 zero |
| `D5`-`D7` | | | Reserved |
| `E0` | NOP | | Do nothing |
| `F0`-`FF` | CALLF | imm12 | Far call through call gate imm12 (the opcode's low 4 bits are imm12's top 4 bits) |

### Addressing modes

ST, LD and LDA use the same seven addressing modes. In ST and LDA the mode
is the low 3 bits of the opcode; in LD it is bits 2-4:

| Mode | Address | Operand syllables |
|---|---|---|
| 1 | ISEL:IX; afterwards ISEL:IX += the value's size in words | none |
| 2 | ISEL:IX + size × index; the index is popped first (a word, sign-extended, or a double word) | none |
| 3 | A popped pointer: a near pointer (word) is ISEL:pointer, a far pointer (double word) its low 24 bits | none |
| 4 | SSEL:(FP + disp) | displacement |
| 5 | *pointer* + dispB, where the pointer is stored at SSEL:(FP + dispA) | two displacements, dispA first |
| 6 | ISEL:IX + disp | displacement |
| 7 | CSEL:PC + disp, where CSEL:PC is the word holding the syllable after the instruction (CB ignored) | displacement |

- **Displacements** are signed word counts. If the first syllable's top bit
  is 0, that syllable alone holds a 7-bit value (−64 to 63). If it is 1,
  its other 7 bits and a second syllable hold a 15-bit value (−16384 to
  16383), high bits first. Examples: `05` = +5, `7F` = −1, `80 05` = +5,
  `FF FF` = −1.
- Frame addresses (mode 4, and FP + dispA in mode 5) wrap at 16 bits within
  SSEL. The others are 24-bit addresses that carry into the selector.
- **Mode 5** follows a pointer that is kept in the frame, such as an argument or
  a local variable, without using IX. The assembler writes it `(FP+3)+2`.
  - The **tag** of the word at FP + dispA gives the pointer's type: a word is a
    near pointer, a double word a far one (its top 8 bits are ignored). Any other
    type is a type error with the address of the pointer.
  - The pointer is read before anything else is done, and is not popped or
    changed. dispB counts words, whatever the value's size, and is there even if
    it is 0.
- There is no SP-relative mode for ST and LD: a procedure's temporaries are at
  known distances from FP. LDA has one (`48`), which also gives SP itself.
- **Near pointers** are relative to ISEL.
- For modes 2 and 3 the program pushes the value first, then the index or
  pointer, which is popped first. An index or pointer that is not an
  integer is a type error.

### Stack effects

The stack before and after each instruction, top item first (*v* is the
value, *i* an index, *p* a pointer, *a* a far pointer):

| Instruction | Modes 1, 4-7 | Modes 2 and 3 |
|---|---|---|
| ST | *v* → (nothing) | *i* or *p*, *v* → (nothing) |
| LD | (nothing) → *v* | *i* or *p* → *v* |
| LDA | (nothing) → *a* | *i* or *p* → *a* |

### Encoding examples

| Syllables | Instruction |
|---|---|
| `04 7E` | ST, frame mode: store the top value at SSEL:(FP − 2) |
| `0A` | LD mode 1, float32: push the float32 at ISEL:IX, then IX += 2 |
| `13` | LD mode 2, float64: pop an index *i*, push the float64 at ISEL:IX + 4*i* |
| `18` | LD mode 3, word: pop a near or far pointer, push the word it points to |
| `21 03` | LD frame mode, double word: push the double word at SSEL:(FP + 3), the first word below the activation record |
| `28 03 02` | LD mode 5, word: push the word 2 words past where the pointer at SSEL:(FP + 3) points |
| `30 81 00` | LD index mode, word: push the word at ISEL:IX + 256 |
| `3C 10` | LD PC-relative, float80: push the float80 at CSEL:PC + 16 |
| `4B` | LDA mode 3: pop a pointer and push it as a far pointer |

### ST

ST pops a value and stores it at the address given by its mode, with its
tags (the type tag on the first word, 15 on the rest). Storing an
activation or interrupt record is a type error. The store is all or
nothing, flags are not changed, and on any trap the stack and IX are
unchanged. Mode 1 advances ISEL:IX past the stored value.

### LD

The loads are opcodes `00mmmttt` (bits from the MSB): the addressing mode
*mmm* (1-7) in bits 2-4 and the type *ttt* in bits 5-7, coded as for Load
Constant:

| ttt | Mnemonic | Type | Words |
|---|---|---|---|
| 0 | LDW | word | 1 |
| 1 | LDL | double word | 2 |
| 2 | LDSF | float32 | 2 |
| 3 | LDDF | float64 | 4 |
| 4 | LDEF | float80 | 5 |
| 5 | LDCS | character slice | 3 |
| 6 | LDPS | packed BCD slice | 2 |
| 7 | | reserved (illegal instruction) | |

So `08`-`0F` are mode 1, `10`-`17` mode 2, and so on up to `38`-`3F` for
mode 7. (Mode 0 of this group is HLT and ST.)

A load reads as many words as its type needs, whatever their tags, and
pushes them tagged with the instruction's type: memory tags are not
trusted, since data written by DMA, for example, is all tagged as words.
For modes 2 and 3 the index or pointer is popped and the value pushed in
its place. Mode 1 advances ISEL:IX past the value. Flags are not changed,
and on any trap the stack and IX are unchanged.

Loading a character or BCD slice pushes the slice, not the string or number it
points to, and does not check either.

Load Constant (`C0`-`C4`) is in effect a load with an immediate operand,
and uses the same type codes 0-4 in its low 3 bits. Neither it nor Load Zero
has a form for a slice. (LDCSF, with an F, loads a float32 constant, not a
character slice.)

### LDA

LDA (Load Effective Address, `49`-`4F`) uses the ST format: the mode in the
low 3 bits, then the displacements of modes 4-7. It pushes the address as a far
pointer, a double word whose low 24 bits are the address and whose top 8
bits are 0. It has no type and no side effects: mode 1 does not advance IX,
and mode 2 adds the index unscaled. For modes 2 and 3 the index or pointer
is popped and replaced by the far pointer, so mode 3 turns a near pointer
into a far one, and so does mode 5 with one in the frame. LDA reads no memory
except the stack, and flags are not changed.

`48` is LDA with a mode of its own, which ST and LD do not have: SSEL:(SP +
disp), wrapping at 16 bits within SSEL, with SP as it was before the address is
pushed. `48 00` therefore pushes the address of the top item. After reserving a
variable amount of stack with [ADDS](#stack-pointer-adjustment-adds-addsd),
`48 02` (LDA SP+2) then `18` (LDW (TOS)) loads the word 2 words above SP.

### JMP

JMP pops a code address and continues there, at syllable 0 (absolute jumps
are word-aligned). As for CALLS, a word is a PC in the current CSEL and a
double word a far address. Flags and privilege are not changed. Any other
type is a type error, with the stack unchanged.

### Branches

A branch is its opcode followed by a displacement in the same encoding as
a memory displacement (one or two syllables, signed), but counting
**syllables** rather than words. The target is the syllable after the
branch plus the displacement, and carries into CSEL. Branches can target
any syllable. Flags are not changed; a branch can only trap while fetching
its displacement.

The conditions are named for a preceding CMP *destination*, *source*. Each
pair differs only in its lowest opcode bit, which inverts the condition:

| Opcode | Branch | Taken when | Opcode | Branch | Taken when |
|---|---|---|---|---|---|
| `50` | BR | always | `51` | | reserved |
| `52` | BEQL | Z | `53` | BNEQ | ¬Z |
| `54` | BLSS | N ≠ V | `55` | BGEQ | N = V |
| `56` | BLEQ | Z or N ≠ V | `57` | BGTR | ¬Z and N = V |
| `58` | BLSSU | ¬C | `59` | BGEQU | C |
| `5A` | BLEQU | ¬C or Z | `5B` | BGTRU | C and ¬Z |
| `5C` | BVS | V | `5D` | BVC | ¬V |

- The unsigned branches rely on C meaning "no borrow" after SUB and CMP of
  integers. CMP of floats, BCD slices or character slices clears C, so use
  the signed branches after it.
- After a **float** CMP, V means unordered (a NaN). Then BLSS and BLEQ are
  taken and BGEQ and BGTR are not; code that must treat NaNs specially
  tests BVS first.

### Loop instructions (SOBGTR, AOBLEQ)

`5E` SOBGTR *dispA*, *dispB* subtracts 1 from the counter at SSEL:(FP +
*dispA*) and branches by *dispB* if the result is greater than 0. `5F`
AOBLEQ adds 1 and branches if the result is less than or equal to 0.

- The counter is a value on the stack, so its **tag gives its type**: a
  word or a double word, compared as a signed number of that width. Any
  other type is a type error. It is written back with its tags.
- *dispA* is a word displacement and *dispB* a syllable displacement, both
  in the usual one- or two-syllable encoding; *dispB* is relative to the
  syllable after the instruction.
- N, Z and V are set from the result (V on signed overflow: the most
  negative value minus 1, or the most positive plus 1); C is not changed.
- On a trap (a type error, or a read-only page) nothing is changed.

SOBGTR counts a loop down to 0: with the counter in a frame slot, a loop
that runs *n* times (for *n* > 0) ends with a single 3-syllable
instruction, `5E dd bb`. [examples/fib.md](../examples/fib.md) uses it
that way, with the procedure's argument as the counter.

AOBLEQ with a branch displacement of 0 (`5F dd 00`) goes on to the next
instruction whether or not the branch is taken, so it is in effect a
3-syllable "add 1 to a frame slot". [examples/collatz.md](../examples/collatz.md)
counts with it that way.

### Conversions overview

Every conversion replaces the top item with a value of its target type:

| Target | Signed | Unsigned |
|---|---|---|
| word | CVTW (`C8`) | CVTWU (`C9`) |
| double word | CVTL (`CA`) | CVTLU (`CB`) |
| float32 | CVTSF (`CC`) | |
| float64 | CVTDF (`CD`) | |
| float80 | CVTEF (`CE`) | |

| From \ to | integer | float |
|---|---|---|
| integer | wraps (keeps the low bits); V or C reports a value that does not fit | exact, except a double word to float32 (rounded as the MCR says) |
| float | truncated toward zero and saturated; V or C reports a value that does not fit; no floating-point exception | widened exactly or narrowed with MCR rounding; floating-point exceptions as usual |

Common idioms:

- **Zero-extend a word**: CVTLU. **Sign-extend a word**: CVTL.
- **Unsigned word to float**: CVTLU, then CVTSF, CVTDF or CVTEF. (The float
  conversions take a double word as signed, so an unsigned double word of
  2³¹ or more has no direct conversion.)
- **Check whether a value fitted**: after CVTW or CVTL, BVS is taken if
  it did not fit. After CVTWU or CVTLU, BGEQU (which tests C set) is taken
  if it did not fit.
- There is no conversion to an integer that rounds by the MCR mode;
  truncation is what C casts need.

### Integer conversions (CVTW, CVTWU, CVTL, CVTLU)

Each replaces the top item with an integer of its target type:

| Source | CVTW (signed word: −32768 to 32767) | CVTWU (unsigned word: 0 to 65535) | CVTL (double word: −2³¹ to 2³¹−1) | CVTLU (unsigned double word: 0 to 2³²−1) |
|---|---|---|---|---|
| word | unchanged | unchanged | sign-extended | zero-extended |
| double word | low 16 bits; out of range unless the value is in −32768 to 32767 | low 16 bits; out of range unless the high word is 0 | unchanged | unchanged |
| float | truncated toward zero (whatever the MCR rounding mode), then saturated to the range; a NaN gives 0 and is out of range | the same, saturating to 0 or FFFF | the same, saturating to 7FFFFFFF or 80000000 | the same, saturating to 0 or FFFFFFFF |

- The signed conversions (CVTW, CVTL) set **V** if the value was out of
  range and clear C. The unsigned ones (CVTWU, CVTLU) set **C** if it was
  out of range and clear V.
- CVTLU is the zero-extending conversion: an integer source always fits.
- All set N and Z from the result.
- No floating-point exception is raised; V or C is the only report.
- CVTW and CVTL also take a BCD slice; see
  [packed BCD instructions](#packed-bcd-instructions). CVTWU and CVTLU do
  not.
- Any other type is a type error. On a trap the stack is unchanged.

### Float conversions (CVTSF, CVTDF, CVTEF)

Each replaces the top item with a float of its target type:

- An integer is taken as signed (a word is sign-extended). A word always
  converts exactly; a double word converted to float32 may be rounded.
- A float is widened exactly, copied unchanged if it already has the target
  type, or narrowed with rounding as the MCR says (an explicit conversion
  may narrow; only implicit narrowing in arithmetic is a type error).
- Exceptions are handled as in float arithmetic: recorded in the MCR, and
  trap 10 (with the stack unchanged) if unmasked. A signalling NaN being
  widened or narrowed is quieted and raises invalid.
- N and Z come from the result; V and C are cleared.
- Any other type is a type error.

### Stack operations (CPY, DLT, CPYP, DLTP, SWP)

These work on whole values: each item's tag gives its size. A reserved or
invalid tag, or an activation or interrupt record, is a type error. DLT
reads only the top item's first word. CPYP turns [*a*, *b*, ...] (top first) into
[*a*, *b*, *a*, *b*, ...]; the two items may differ in size. CPYP, DLTP
and SWP are all or nothing: if anything faults, the stack is unchanged.
None of these changes the flags.

### Stack pointer adjustment (ADDS, ADDSD)

ADDS pops a signed integer (a word or a double word) and adds it to SP;
ADDSD adds an inline displacement, encoded as for ST. Both count **words**.
The stack grows downward, so a **negative** amount reserves space and a
positive one removes words.

- The ADDS amount counts from SP as it is once the amount has been popped,
  so `LDCW n`, ADDS and ADDSD *n* have the same effect.
- SP wraps at 16 bits within SSEL. Only the low 16 bits of a double word
  amount therefore matter.
- The words passed over are neither read nor written. Removed words need
  not be whole values. Reserved words keep whatever values and **tags**
  were there: store to them (which sets the tags) before using them as
  typed stack items, for example as a SOBGTR counter.
- Because nothing is touched, stack overflow is not detected until the
  space is used. A reservation larger than the guard area can step right
  over it.
- An ADDS amount of any other type is a type error, with the stack
  unchanged. Flags are not changed.

A procedure can reserve its local variables on entry; RET discards them:

```
A1 7C       ADDSD -4     4 words of locals, at FP-4 to FP-1
C0 00 07    LDCW 7
04 7F       ST FP-1      initialise one of them
...
40          RET
```

### Index register (POPX, POPXS, PSHX, PSHXL, PSHXS)

| Instruction | Stack (top first) | Operation |
|---|---|---|
| POPX (`A2`) | *near pointer* → (nothing) | IX = the word; ISEL is not changed |
| POPX (`A2`) | *far pointer* → (nothing) | ISEL:IX = the pointer's low 24 bits |
| POPXS (`A3`) | *word* → (nothing) | ISEL = the word's low byte |
| PSHX (`A4`) | (nothing) → *word* | Push IX |
| PSHXL (`A5`) | (nothing) → *far pointer* | Push ISEL:IX as a double word, its top 8 bits 0 |
| PSHXS (`A6`) | (nothing) → *word* | Push ISEL, zero-extended |

- POPX goes by the type on the stack, as CALLS and JMP do. Any type other
  than a word or a double word is a type error; for POPXS, so is a double
  word.
- None is privileged, and flags are not changed. On a trap the stack, IX and
  ISEL are unchanged.
- LDA then POPX adds to ISEL:IX: `4E 04 A2` (LDA IX+4, POPX) moves it on by
  4 words, carrying into ISEL.

To follow a pointer that is an argument or a local variable, a procedure does
not need the index register: [mode 5](#addressing-modes) does it. One that uses
the register, for example to step through an array, can keep its caller's value
on the stack:

```
A5                PSHXL            save the caller's ISEL:IX, at FP-2
C1 03 00 00 01    LDCL 010300
A2                POPX             ISEL:IX = 01:0300
30 02             LDW IX+2         the word at 01:0302
...
21 7E             LDL FP-2
A2                POPX             restore it
40                RET
```

### Math control register (POPMC, PSHMC, ORMC, ANDMC)

| Instruction | Stack (top first) | Operation |
|---|---|---|
| POPMC (`98`) | *word* → (nothing) | MCR = the word |
| PSHMC (`99`) | (nothing) → *word* | Push MCR |
| ORMC (`9A`) | *word* → (nothing) | MCR = MCR OR the word |
| ANDMC (`9B`) | *word* → (nothing) | MCR = MCR AND the word |

- Any type other than a word is a type error. None is privileged, and the PSW
  flags are not changed. On a trap the stack and MCR are unchanged.
- All 16 bits are moved as they are, reserved bits included.
- Unmasking an exception affects later operations only: it does not trap for
  one already recorded in the last-exception field.

For example, `C0 00 18 9A` (LDCW 0018, ORMC) selects rounding toward zero, and
`C0 FE FF 9B` (LDCW FEFF, ANDMC) makes a float division by zero trap.

### Program status word (POPSW, PSHSW, ORSW, ANDSW)

| Instruction | Stack (top first) | Operation |
|---|---|---|
| POPSW (`9C`) | *word* → (nothing) | PSW = the word |
| PSHSW (`9D`) | (nothing) → *word* | Push PSW |
| ORSW (`9E`) | *word* → (nothing) | PSW = PSW OR the word |
| ANDSW (`9F`) | *word* → (nothing) | PSW = PSW AND the word |

- **In user mode** they work on the low four bits only, the flags N, Z, V and
  C. PSHSW pushes the other bits as 0; POPSW, ORSW and ANDSW leave them as they
  were, whatever the operand says. They do not trap, so code that tries to
  change EIE, for example, must be in supervisor mode to have any effect.
- **In supervisor mode** they work on the whole PSW, except that CB is never
  changed, since it is part of the address of the next instruction. Every
  other bit is written as given, reserved bits included. In the word PSHSW
  pushes, CB says which syllable follows the PSHSW.
- Any type other than a word is a type error, in either mode. On a trap the
  stack and PSW are unchanged.
- The new mode, priority, EIE and VME apply from the next instruction on. An
  interrupt that was held off can be taken before that instruction.
- After a change of VME the next instruction is fetched, and the stack used,
  through the new translation, so both should be mapped to the same addresses.
  Changing VME does not flush the TLB; use POPPD or FLSHPG if the page tables
  have changed.
- Clearing SVE continues in user mode at the next instruction, on the same
  stack. To start or resume a program, use RET, which changes the address,
  stack and PSW together ([Starting up](#starting-up)).

A critical section that interrupts must not disturb (in supervisor mode):

```
9D          PSHSW        save the PSW
C0 FF BF    LDCW FFBF
9F          ANDSW        clear EIE
...
9C          POPSW        restore it: EIE is as it was before
```

### Control registers (POPPD to PSHISPS)

All of these are privileged.

| Instruction | Stack (top first) | Operation |
|---|---|---|
| POPPD (`A8`) | *word* → (nothing) | PDR = the word's low 12 bits; flush the TLB |
| POPCGT (`A9`) | *word* → (nothing) | CGTR = the word |
| POPISP (`AA`) | *word* → (nothing) | ISP = the word; ISSEL is not changed |
| POPISP (`AA`) | *far pointer* → (nothing) | ISSEL:ISP = the pointer's low 24 bits |
| POPISPS (`AB`) | *word* → (nothing) | ISSEL = the word's low byte |
| PSHPD (`AC`) | (nothing) → *word* | Push PDR, zero-extended |
| PSHCGT (`AD`) | (nothing) → *word* | Push CGTR |
| PSHISPL (`AE`) | (nothing) → *far pointer* | Push ISSEL:ISP as a double word, its top 8 bits 0 |
| PSHISPS (`AF`) | (nothing) → *word* | Push ISSEL, zero-extended |

- Any other type is a type error. Flags are not changed, and on a trap the
  stack and the registers are unchanged.
- With virtual memory on, POPPD takes effect from the next instruction fetch,
  so the code and stack in use must be mapped by the new directory too.
- Changing ISSEL:ISP while on the interrupt stack does not move the stack in
  use; the new value is used by the next entry with IST clear.

### Flush Page (FLSHPG)

FLSHPG (`A7`) pops a near pointer (a word, relative to ISEL) or a far pointer
(a double word, its top 8 bits ignored) and invalidates the TLB entry for the
page it points into; any address in the page will do. The next access to that
page reads the page tables again.

- The address is not translated: the page need not be present, and it is not
  an error if the TLB has no entry for it.
- It affects only the TLB of the CPU that executes it.
- It is **privileged**. Any other type is a type error. Flags are not changed,
  and on a trap nothing is changed.

After changing the page table entry for the page at 01:2300:

```
C1 23 00 00 01    LDCL 00012300
A7                FLSHPG
```

### Load Zero (LDZW to LDZEF)

Push a zero of the type in the low 3 bits (coded as for LD and Load
Constant), tagged with that type. Each is a single syllable; the main use is
reserving a typed slot for a procedure's result (see
[the calling convention](#calling-convention)). Flags are not changed.

### Load Constant (LDCW to LDCEF)

Push the inline constant with its type's tag. The bits are pushed exactly
as written: a float constant is not normalised, and a signalling NaN stays
signalling.

### Records (SPLTR, MKR, MKIR)

These convert between a record on top of the stack and its separate words:

| Instruction | Top of the stack before | After |
|---|---|---|
| SPLTR | an [activation record](#activation-records) | 3 words |
| SPLTR | an [interrupt record](#interrupt-records) | 6 words |
| MKR | 3 words | an activation record |
| MKIR | 6 words | an interrupt record |

- The conversion is in place: only the tags change. The words keep their
  order, with word 0 (the return PC) on top, so a program building a record
  pushes its last word first. SP and the flags are not changed.
- The contents are not checked, and reserved bits are kept as they are.
- SPLTR gives a type error if the top item is not a record. MKR and MKIR
  give one unless each of the 3 or 6 items is a word (tag 0); a double word
  does not count as two words.
- **MKIR is privileged**. SPLTR and MKR are not: a return through an activation
  record cannot change privilege.
- All or nothing: if anything traps, the stack is unchanged.

RET returns through the record at FP, not the one on top of the stack. On
entry to a handler SP and FP both point at its interrupt record, so the
handler can take that record apart, change it and return through it. This
one resumes the interrupted program at PC `0200` (same CSEL and CB) instead
of where it was:

```
C5          SPLTR        the record at FP becomes six words
81          DLT          remove word 0, the return PC
C0 02 00    LDCW 0200    the new return PC
C7          MKIR         a record at FP again
40          RET
```

### MKCS

MKCS (`60`) pops a length in characters (the top item), then a pointer, and
pushes a [character slice](#character-slices) that starts at base character
0 of the word the pointer names, with the reserved bits 0.

- The length and pointer may each be a word or a double word; a word pointer
  is near (relative to ISEL). Any other type is a type error.
- The length is unsigned, so the word `FFFF` is 65535. A double word above
  65535 raises trap 13.
- The string is not accessed, and flags are not changed.
- The slice can be a word longer than the operands, so MKCS can overflow
  the stack. On any trap the stack is unchanged.

CPY, DLT, CPYP, DLTP, SWP and ST handle the slice like any other value, and
LDCS loads one. MKCS always makes base character 0; for a string that starts
at the second character of a word, a program builds the slice's three words
in memory and loads them with LDCS, which ignores their tags. [MOVC](#movc),
[MOVCL](#movcl), [MOVCLP](#movclp), [MOVCR](#movcr) and
[MOVCRP](#movcrp) copy a string, [ADD](#add) appends one, [FILL](#fill) fills one, [CMP](#cmp)
compares two, and [GETC](#getc) and [PUTC](#putc) read and
write one character at a time. [SCAN](#scan) and [SEEK](#seek) look for a character. Other
arithmetic, logic, conversions and TST give a type error.

### MOVC

MOVC (`62`, Move Characters) copies what the **source** slice, the top item,
points to over what the **destination** slice below it points to. It then
pops the source slice; the destination slice stays, unchanged. Flags are not
changed.

- The slices must be two [character slices](#character-slices) or two
  [BCD slices](#packed-bcd-slices). Anything else is a type error.
- If the source's length is greater than the destination's, trap 13 is
  raised, whatever the characters or digits are, and nothing is copied.
- The source and destination may overlap: the destination gets what the
  source held before the instruction.
- **Character slices**: the source's characters are copied to the start of
  the destination. Destination characters after them are left as they were.
  - This is a [long instruction](#long-instructions). An interrupt or a page
    fault part way through leaves a restart index, the number of characters
    already copied, on the stack above the slices. Those characters stay
    copied.
  - With PSW.IP set, MOVC pops that index and copies the rest. It is a type
    error, which leaves the stack and IP unchanged, if the top item is not a
    word or the two items below it are not character slices. The index is not
    checked: if it is past the end of the source, nothing more is copied.
  - Characters are copied first to last, unless the destination starts
    inside the source, after its first character. They are then copied last
    to first, and the restart index counts from the end.
  - Overlap is judged by virtual address, so two strings that overlap only
    because their pages map to the same memory are not recognised.
- **BCD slices**: the destination is cleared and the source's digits are
  stored right-aligned with its sign, so the two numbers are equal. The sign
  is written as C or D, and a zero is always plus.
  - An invalid digit or sign in the source raises trap 12. The old
    destination number is not read, so it need not be valid.
  - This is not a long instruction: at most 9 words are written, all or
    nothing. On any trap memory, the stack and IP are unchanged.

For example, this copies the 5 characters at `0200` to the start of the 16 at
`0210`, leaving the destination slice on the stack:

```
C0 02 10  C0 00 10  60    LDCW 0210, LDCW 16, MKCS   destination slice
C0 02 00  C0 00 05  60    LDCW 0200, LDCW 5, MKCS    source slice
62                        MOVC
```

### MOVCL

MOVCL (`63`, Move Characters Left-Aligned) is [MOVC](#movc) with three
differences: a source longer than the destination is cut short instead of
raising trap 13, BCD digits are aligned at the left, and it sets flags. The
operands, type errors, overlap and what is left on the stack are the same.

- **Flags**, which MOVCLP, MOVCR and MOVCRP set in the same way:
  - Z: the characters or digits copied fill the whole destination. Padding does
    not count. So Z is clear if the source is shorter than the destination.
  - V: some characters or digits of the source were cut off, because it is
    longer than the destination. Z is then set too.
  - N and C are not changed, so the signed branches mean nothing here: use
    BEQL, BNEQ, BVS and BVC.
  - Only the lengths matter, not the characters or digits: V is set even if all
    the digits cut off are 0.
  - On a trap, or while an interrupted move is not finished, no flag is changed.

- **Character slices**: as many characters are copied as fit, starting with
  the first. Source characters that do not fit are not read. This is a
  [long instruction](#long-instructions), exactly as for MOVC.
- **BCD slices**: the source's first digits replace the destination's first
  digits, as many as both have. The destination's remaining digits are left
  alone, not cleared.
  - The destination gets the source's sign, written as C or D, but plus if
    the number it then holds is zero.
  - An invalid digit or sign anywhere in the source raises trap 12, even in
    a digit that does not fit. The destination's old digits and sign are not
    checked, so an invalid digit that is left alone stays.
  - As for MOVC, the number is written all or nothing.

For example, with the source −12 (2 digits, `12D`):

| Destination before | MOVC | MOVCL |
|---|---|---|
| `99999C` (5 digits) | `00012D` | `12999D` |
| `9C` (1 digit) | trap 13 | `1D` |

### MOVCLP

MOVCLP (`64`, Move Characters Left-Aligned with Padding) is
[MOVCL](#movcl) with a third operand, the **padding**, on top of the source
slice. The padding replaces the characters or digits of the destination that
the source does not reach. The padding and the source slice are popped; the
destination slice stays.

- The padding must be a word; anything else is a type error.
- **Character slices**: the padding character is the padding's low byte (bits
  8-15). The high byte is ignored.
  - The padding is written after everything has been copied, so the result is
    right even where the padded part of the destination overlaps the source.
  - This is a [long instruction](#long-instructions), as for MOVC. The restart
    index is on top of the padding, and counts the characters copied and then
    those padded: up to the destination's length. With PSW.IP set, it is a
    type error if the index and the padding are not words or the two items
    below them are not character slices.
- **BCD slices**: the padding digit is the padding's low 4 bits (bits 12-15).
  The other bits are ignored.
  - A padding digit above 9 raises trap 12 with the address of the padding on
    the stack, even if there is nothing to pad.
  - The sign is as for MOVCL. All of the destination is replaced, so its old
    contents do not matter.

For example, with the source −12 and the destination `99999C` (5 digits),
padding 0 gives `12000D` and padding 7 gives `12777D`.

This fills the 16 characters at `0210` with the 5 at `0200` and then spaces:

```
C0 02 10  C0 00 10  60    LDCW 0210, LDCW 16, MKCS   destination slice
C0 02 00  C0 00 05  60    LDCW 0200, LDCW 5, MKCS    source slice
C0 00 20                  LDCW 0020                  a space
64                        MOVCLP
```

A source slice of length 0 fills the whole destination with the padding;
[FILL](#fill) does that without a source.

### MOVCR

MOVCR (`65`, Move Characters Right-Aligned) is [MOVCL](#movcl) aligned at
the right: the last character or digit of the source goes to the last of the
destination, the one before it to the one before, and so on, until either
runs out. The operands, type errors, overlap, flags and what is left on the
stack are as for MOVCL.

- If the source is longer, its **first** characters or digits are the ones
  left out, and V is set.
- If the destination is longer, its first characters or digits are left
  alone.
- **Character slices**: characters that do not take part are neither read nor
  written. This is a [long instruction](#long-instructions), exactly as for
  MOVC. Which way the characters are copied depends on whether the parts that
  take part overlap.
- **BCD slices**: the sign, and what is checked, are as for MOVCL. MOVCR
  differs from MOVC only in that a source with too many digits does not trap
  and that the destination's other digits are not cleared.

For example, with the source −123 (3 digits, `123D`):

| Destination before | MOVC | MOVCL | MOVCR |
|---|---|---|---|
| `99999C` (5 digits) | `00123D` | `12399D` | `99123D` |
| `99C` (2 digits) | trap 13 | `12D` | `23D` |

With the source `abc`, the destination `ZZZZZ` becomes `ZZabc`, and `ZZ`
becomes `bc`.

### MOVCRP

MOVCRP (`66`, Move Characters Right-Aligned with Padding) is
[MOVCR](#movcr) with a **padding** operand on top of the source slice. The
padding replaces the characters or digits at the start of the destination that
the source does not reach.

The padding operand, its type errors, trap 12 for a padding digit above 9, and
what is left on the stack are as for [MOVCLP](#movclp). So is the order for
character slices: everything is copied first and the padding is written after
it, from the start of the destination. The restart index counts the characters
copied, then those padded, and the rules for resuming with PSW.IP set are the
same.

For BCD slices, padding 0 gives the same number as MOVC, except that a source
with too many digits loses its first digits instead of raising trap 13.

For example, with the source −12 (2 digits) and the destination `99999C`
(5 digits), padding 0 gives `00012D` and padding 7 gives `77712D`. With the
source `abc`, a destination of 5 characters and a padding of `*` (`002A`), the
result is `**abc`.

### FILL

FILL (`67`) pops a word, the **padding**, and replaces every character or
digit of the **destination** that the slice below it points to. The
destination slice stays on the stack, unchanged. Flags are not changed.

- The padding must be a word, and the item below it a
  [character slice](#character-slices) or a [BCD slice](#packed-bcd-slices).
  Anything else is a type error.
- **Character slices**: every character becomes the padding's low byte (bits
  8-15). The high byte is ignored.
  - This is a [long instruction](#long-instructions). The restart index, on
    top of the padding, is the number of characters already filled, from the
    first. With PSW.IP set, FILL pops that index and fills the rest. It is a
    type error, which leaves the stack and IP unchanged, if the index and the
    padding are not words or the item below them is not a character slice. The
    index is not checked: if it is past the end, nothing more is filled.
- **BCD slices**: every digit becomes the padding's low 4 bits (bits 12-15).
  The other bits are ignored.
  - The sign becomes plus (`C`). The old number is not read, so it need not be
    valid.
  - A digit above 9 raises trap 12 with the address of the padding on the
    stack, even if the length is 0.
  - This is not a long instruction: the number is written all or nothing. On
    any trap memory, the stack and IP are unchanged.

For example, padding 0 sets a BCD number to zero, and padding 9 sets one of 5
digits to `99999C`. This fills the 16 characters at `0210` with spaces:

```
C0 02 10  C0 00 10  60    LDCW 0210, LDCW 16, MKCS   destination slice
C0 00 20                  LDCW 0020                  a space
67                        FILL
```

### GETC

GETC (`68`, Get Character) takes the first character or digit from the slice
on top of the stack, a [character slice](#character-slices) or a
[BCD slice](#packed-bcd-slices). It pushes that character or digit as a word,
with the unused high bits 0, and changes the slice below it to start at the
next one, with a length 1 less. Z is set if it was the last one, so that the
slice is now empty, and cleared if not. N, V and C, and memory, are not changed.

- Any other type is a type error.
- If the slice's length is 0, there is nothing to take, and trap 13 is raised
  with the address of the slice on the stack.
- The slice's reserved bits become 0.
- **BCD slices**: digits are taken from the most significant. The slice that is
  left is still a valid number, with the same sign. The sign is never taken and
  not checked.
  - A digit above 9 raises trap 12 with the address of the word that holds it.
- Only the word holding the character or digit is read.
- The word needs room, so GETC can overflow the stack. On any trap the stack and
  the flags are unchanged.

For example, with a slice of the string `abc` on top, GETC leaves `0061` on top
of a slice of `bc`, with Z clear.

LDC and ST do not change the flags, so a loop can put the character somewhere
before it tests Z. This one prints the string on the console terminal, whose
registers start at `FF000`. It waits until bit 0 (READY) of the status register
at `FF002` is set before it writes each character to `FF003`. The string must
not be empty:

```
C1 F0 00 00 0F  A2        LDCL 000FF000, POPX        ISEL:IX = the registers
30 02                     LDW IX+2                   the output status
86                        TST                        READY is the sign
55 7B                     BGEQ -5                    wait: back to LDW
68                        GETC
06 03                     ST IX+3                    print it
53 76                     BNEQ -10                   back to LDW
```

### PUTC

PUTC (`69`, Put Character) is the inverse of [GETC](#getc). It pops a word, the
character or digit, and writes it over the first character or digit of the
slice below, a [character slice](#character-slices) or a
[BCD slice](#packed-bcd-slices). It then changes that slice to start at the next
one, with a length 1 less. Z is set if it was the last one, so that the slice is
now empty, and cleared if not. N, V and C are not changed.

- The top item must be a word, and the item below it one of those slices.
  Anything else is a type error.
- A character is the word's low byte (bits 8-15) and a digit its low 4 bits (bits
  12-15). The other bits are ignored.
- If the slice's length is 0, there is no room, and trap 13 is raised with the
  address of the slice on the stack.
- The slice's reserved bits become 0.
- **BCD slices**: digits are written from the most significant. The sign is
  neither written nor checked, so the program has to provide one, for example
  with [FILL](#fill).
  - A digit above 9 raises trap 12 with the address of the popped word on the
    stack.
- Only that character or digit changes in memory. The word it is in becomes tag 0,
  and is updated atomically.
- On any trap memory, the stack and the flags are unchanged.

For example, with `0061` on top of a slice of the string `xyz`, PUTC changes the
string to `ayz` and leaves a slice of `yz`, with Z clear.

### TAKE

TAKE (`6A`) pops a **length** and cuts the slice below it, a
[character slice](#character-slices) or a [BCD slice](#packed-bcd-slices), to that
many characters or digits. The slice keeps its start, so what is left is its
first characters or digits. Flags are not changed.

- The length is a word or a double word, and unsigned: the word `FFFF` is 65535.
  Any other type, or an item below it that is not a slice, is a type error.
- A length greater than the slice's raises trap 13 with the address of the length
  on the stack. An equal length leaves the slice as long as it was, and 0 makes
  it empty.
- The slice's reserved bits become 0.
- The string or number itself is neither read nor changed. On any trap the stack
  is unchanged.
- **BCD slices**: the sign is not moved. Unless the length stays the same, the
  nibble after the slice's last digit is the number's next digit, not a sign:
  - [GETC](#getc) and [PUTC](#putc) work on the slice, since they do not use the
    sign.
  - Instructions that read it as a number raise trap 12.
  - Instructions that write a number to it, such as [FILL](#fill) and CVTD, put
    their sign over that next digit.

For example, with the word 5 on top of a slice of the string `Hello, world`, TAKE
leaves a slice of `Hello`.

### DROP

DROP (`6B`) is the counterpart of [TAKE](#take): it pops a **length** and removes
that many characters or digits from the start of the slice below it. The slice
keeps its end, and its length is less by the number removed. Flags are not
changed.

- The operands, type errors, trap 13, reserved bits and what happens on a trap
  are as for TAKE. Dropping the slice's whole length leaves it empty, and 0 leaves
  it as it was.
- The string or number itself is neither read nor changed.
- **BCD slices**: what is left ends with the number's sign, so it is still a valid
  number: its last digits, with the same sign.

For example, with the word 7 on top of a slice of the string `Hello, world`, DROP
leaves a slice of `world`. DROP and then TAKE give any part of a string.

### SCAN

SCAN (`6C`, Scan for Characters) pops a word or a double word, whose 2 or 4 bytes
are the characters to look for, and searches the string of the
[character slice](#character-slices) below it for the first character that equals
any of them.

- If there is one, the slice then starts at that character, keeping its end, and
  Z is cleared.
- If there is none, the slice becomes empty, starting at its old end, and Z is
  set. This includes a slice that was empty already.
- N, V and C are not changed. The slice's reserved bits become 0.
- Every byte counts, also a 0: the word `0020` finds a space or a NUL. To look for
  fewer characters, repeat one: `2020` finds only a space. The order of the bytes
  does not matter.
- Anything else on the stack, including a BCD slice, is a type error.
- The string is not changed, and nothing after the word that holds the match is
  read.
- This is a [long instruction](#long-instructions). The restart index, on top of
  the word or double word, is the number of characters already found not to match.
  The slice does not change until the search is over. If storing it faults, the
  index is that of the match, or the length if there is none.
- With PSW.IP set, SCAN pops that index and carries on from there. It is a type
  error, which leaves the stack and IP unchanged, if the index is not a word or
  the operands below it are of the wrong types. The index is not checked: if it is
  past the end, nothing is found.

For example, with `2C20` (a comma and a space) on top of a slice of the string
`Hello, world`, SCAN leaves a slice of `, world`, with Z clear. The length before
less the length after is the length of the first word, `Hello`.

### SEEK

SEEK (`6D`, Seek Past Characters) is [SCAN](#scan) for the first character that
does **not** equal any of the 2 or 4 bytes: it moves the slice past the characters
that do.

- If there is such a character, the slice starts at it, and Z is cleared. If the
  first character is one, the slice starts where it did.
- If every character equals one of the bytes, or the slice was empty already, the
  slice becomes empty, starting at its old end, and Z is set.
- Everything else is as for SCAN, including the other flags, type errors, and how
  it is interrupted and resumed. The restart index is the number of characters
  already passed over.

For example, with `2C20` on top of a slice of `, world`, SEEK leaves a slice of
`world`, with Z clear. SCAN and SEEK in turn split a string into words.

### Packed BCD instructions

These work on the numbers that [BCD slices](#packed-bcd-slices) point to.
The stack is shown top item first:

| Instruction | Stack | Operation |
|---|---|---|
| MKPS (`61`) | *length*, *pointer* → *slice* | Make a slice that starts at base digit 0 of the word the pointer names |
| CVTD (`CF`) | *integer*, *slice* → *slice* | Store the signed integer as the slice's number |
| CVTW, CVTL | *slice* → *integer* | Read the number as a signed word or double word |
| ADD, SUB, MUL, DIV, RMD | *source*, *destination* → *destination* | Destination number = destination number *op* source number, **in memory** |
| MOVC (`62`) | *source*, *destination* → *destination* | Destination number = source number; see [MOVC](#movc) |
| MOVCL (`63`) | *source*, *destination* → *destination* | Replace the destination's first digits and sign with the source's; see [MOVCL](#movcl) |
| MOVCLP (`64`) | *padding*, *source*, *destination* → *destination* | The same, with the remaining digits replaced by a padding digit; see [MOVCLP](#movclp) |
| MOVCR (`65`) | *source*, *destination* → *destination* | Replace the destination's last digits and sign with the source's; see [MOVCR](#movcr) |
| MOVCRP (`66`) | *padding*, *source*, *destination* → *destination* | The same, with the remaining digits replaced by a padding digit; see [MOVCRP](#movcrp) |
| FILL (`67`) | *padding*, *destination* → *destination* | Replace every digit with the padding digit and make the sign plus; see [FILL](#fill) |
| GETC (`68`) | *slice* → *digit*, *slice* | Push the first digit as a word and move the slice past it; Z if it was the last; see [GETC](#getc) |
| PUTC (`69`) | *digit*, *slice* → *slice* | Write the digit over the first one and move the slice past it; see [PUTC](#putc) |
| TAKE (`6A`) | *length*, *slice* → *slice* | Cut the slice to its first digits; see [TAKE](#take) |
| DROP (`6B`) | *length*, *slice* → *slice* | Remove the slice's first digits; see [DROP](#drop) |
| CMP | *source*, *destination* → (nothing) | Compare the numbers |
| TST | *slice* → (nothing) | Compare the number with zero |

- **MKPS**: the length and pointer may each be a word or a double word; a
  word pointer is near (relative to ISEL). A length outside 0-31 raises
  trap 13. Flags are not changed.
- **Results** of arithmetic and CVTD that do not fit the destination's length keep their low
  digits and set V. N and Z come from the number stored; C is cleared. The
  moves MOVCL, MOVCLP, MOVCR and MOVCRP set Z and V from the lengths; see
  [MOVCL](#movcl). MOVC and FILL do not change the flags.
- **DIV** truncates toward zero and **RMD** takes the dividend's sign, as
  for integers. A zero divisor raises trap 11.
- **CVTW and CVTL** keep the low 16 or 32 bits and set V if the number does
  not fit, as they do for an integer. N and Z come from the result; C is
  cleared.
- **CMP** sets N if destination < source and Z if they are equal (+0 = −0),
  so the signed branches work. **TST** sets N and Z from the number. Both
  clear V and C, so the unsigned branches mean nothing here.
- An invalid digit or sign in an operand raises **trap 12**, before the
  check for a zero divisor. CVTD, the moves and FILL do not check the old
  destination number.
- The operands may overlap in memory: both are read before the result is
  written.
- On any trap, memory, the stack and the flags are unchanged.
- Every other arithmetic, logic or conversion instruction gives a type
  error on a BCD slice, and so does an integer or float paired with one,
  except in CVTD, PUTC, TAKE and DROP and as the padding of MOVCLP, MOVCRP and FILL.

CPY, DLT, CPYP, DLTP, SWP and ST handle the slice itself like any other
value, and LD type 6 loads one. MKPS always makes base digit 0; for another
base digit, a program builds the slice's two words in memory and loads them
with LD, which ignores their tags.

For example, this computes 1000 − 1 (decimal) in 5-digit numbers at `0200` and
`0210`:

```
C0 02 00  C0 00 05  61    LDCW 0200, LDCW 5, MKPS    destination slice
C0 03 E8  CF              LDCW 1000, CVTD
C0 02 10  C0 00 05  61    LDCW 0210, LDCW 5, MKPS    source slice
C0 00 01  CF              LDCW 1, CVTD
8B                        SUB                        0200: 0099 9C..
```

### ADD

The popped top item is the **source**, the next item down the
**destination**. The result replaces the destination, keeps the
destination's type, and SP moves up past the source. On any trap, including
a type error, the stack is unchanged, except for a restart index (below).

- **Integers** (word, double word), at the destination's width (16 or 32
  bits). A word source is sign-extended into a double word destination; a
  double word source into a word destination is a type error.
  - N: the result's top bit. Z: the result is zero.
  - V: signed overflow. C: carry out of the top bit (after sign
    extension).
- **Floats**: see [section 8](#8-floating-point).
- **BCD slices**: see [packed BCD instructions](#packed-bcd-instructions),
  also for SUB, MUL, DIV, RMD, CMP and TST.
- **Character slices**: ADD appends the source's string. It copies as many
  characters as fit to the start of the destination, as [MOVCL](#movcl)
  does, pops the source slice, and makes the destination slice start after the
  last character copied, with its length less by the number copied. The slice
  left is the room that remains, so the next ADD carries on from there.
  - The flags are MOVCL's: Z if the destination is now full (the slice left
    has length 0), V if part of the source was cut off. N and C are not changed.
  - The destination slice's reserved bits become 0.
  - This is a [long instruction](#long-instructions). The restart index is the
    number of characters copied, and the slices do not change until all are. If
    storing the new destination slice faults, the index says that everything has
    been copied.
  - With PSW.IP set, ADD pops that index and copies the rest. It is a type
    error, which leaves the stack and IP unchanged, if the top item is not a
    word or the two items below it are not character slices.
  - SUB and the other arithmetic instructions do not take character slices.
- An integer and a float together, or any other type, is a type error.

### SUB

SUB subtracts the popped source from the next item down; operands,
types, results and traps work as for ADD.

- Integers: computed as destination + (NOT source) + 1 at the
  destination's width, after sign extension. N and Z come from the result;
  C is set when there is **no borrow** (the destination is at least the
  source as unsigned numbers, so x − 0 sets C); V is set on signed overflow
  of the true difference (so 0 − 8000 sets V).
- Floats: the source's sign bit is flipped (also for a NaN), then the
  float add is done under the MCR rules.

### MUL

MUL multiplies the next item down by the popped source; operands, types,
results and traps work as for ADD.

- Integers: the product is computed after sign extension, and the low 16
  or 32 bits (the destination's width) are kept. N and Z come from the
  kept result. V is set when the signed product does not fit; C is set
  when the unsigned product (both operands read as unsigned numbers of
  that width) does not fit. The low half is the same either way, so one
  instruction serves signed and unsigned code, which test V or C.
- Floats: IEEE multiply under the MCR rules
  ([section 8](#8-floating-point)).

### FMAD

FMAD (fused multiply-add) works like MUL followed by ADD. The stack holds
the **addend**, the **multiplicand** and, on top, the **multiplier**:

    before:  ... addend  multiplicand  multiplier   (top)
    after:   ... addend + multiplicand × multiplier

The result replaces the addend and keeps its type; the multiplicand and
multiplier are popped. On any trap, including a type error, the stack is
unchanged.

- Types, as MUL then ADD would need them: the multiplier may be no wider
  than the multiplicand, and the multiplicand no wider than the addend.
  All three must be integers or all three floats; anything else is a type
  error.
- **Integers**: the product is computed as MUL computes it, at the
  multiplicand's width (a word multiplier sign-extended), then
  sign-extended to the addend's width and added as ADD adds. N and Z come
  from the result. V is set if the multiply or the add overflowed as
  signed numbers, and C if either overflowed as unsigned numbers, so an
  overflowing product is never lost.
- **Floats**: the multiplicand and multiplier are promoted to the addend's
  type, then addend + multiplicand × multiplier is computed exactly and
  **rounded once** (IEEE 754 fusedMultiplyAdd), under the MCR rules
  ([section 8](#8-floating-point)). The result can therefore differ from
  MUL then ADD, which rounds twice. All three float formats are fused,
  float80 included.
  - ∞ × 0, and an infinite product added to an infinity of the opposite
    sign, raise invalid and give the default NaN.
  - NaN operands propagate x86-style, the multiplicand checked first, then
    the multiplier, then the addend.
  - An exactly zero result is +0 (−0 when rounding toward minus infinity),
    unless the product and the addend are zeros of the same sign.

### DIV and RMD

DIV divides the next item down (the **dividend**) by the popped source
(the **divisor**), and RMD replaces the dividend with the remainder.
Operands, types, results and traps work as for ADD: the result keeps the
dividend's type.

- **Integers** are divided as signed numbers (a word divisor is
  sign-extended), the quotient **truncated toward zero**. The remainder is
  dividend − quotient × divisor, so it has the dividend's sign or is zero:
  −7 DIV 2 = −3 and −7 RMD 2 = −1.
  - N and Z come from the result; C is cleared.
  - V is set only for the most negative number DIV −1, whose quotient
    does not fit: the result is the most negative number. RMD gives 0
    there, with V clear.
  - A **zero divisor** raises trap 11 (integer divide by zero) before
    anything is written, so the stack is unchanged.
  - There is no unsigned division yet.
- **Floats**, under the MCR rules ([section 8](#8-floating-point)):
  - DIV is the IEEE division. A finite nonzero number divided by zero
    raises divide-by-zero and gives a signed infinity; 0 / 0 and ∞ / ∞
    raise invalid.
  - RMD is the **IEEE remainder**: x − n × y, where n is x / y rounded to
    the nearest integer, ties to even, so the result lies within ±y/2
    (7 RMD 2 = −1, 5 RMD 2 = 1). It is always exact. A zero divisor or an
    infinite dividend raises invalid.

### ASHL

ASHL (arithmetic shift left) pops a **shift amount** and shifts the item
below it, which keeps its type. Both must be integers (word or double
word); anything else is a type error. The amount is signed, and may be
wider or narrower than the value.

- A positive amount shifts left, filling the vacated bits with zeros.
- A negative amount shifts right by its magnitude, filling the vacated bits
  with copies of the sign bit (dividing by a power of 2, rounding toward
  minus infinity).
- An amount of the value's width or more shifts every bit out: left gives 0,
  right gives all copies of the sign bit (0 or −1).
- Flags: N if the result is negative, Z if it is zero. V is set if a left
  shift changes the sign bit at any point during the shift, which is
  exactly when the result is not the value × 2^amount; a right shift
  clears V. **C** receives the last bit shifted out, and is cleared for an
  amount of 0. Past the width the shift goes on moving out fill bits, so C
  is then 0 for a left shift and the sign bit for a right shift.
- On a trap the stack is unchanged.

### LSHL

LSHL (logical shift left) works as ASHL, with the same operands, amounts
and traps, but treats the value as unsigned bits:

- Both directions fill the vacated bits with **zeros**, so a negative
  amount is an unsigned division by a power of 2.
- An amount of the value's width or more gives 0.
- N if the result's top bit is set, Z if it is zero, V cleared. C receives
  the last bit shifted out, as for ASHL (0 past the width, either way).

### ROTL

ROTL (rotate left) works as LSHL, with the same operands and traps, but
the bits moved out of one end come back in at the other:

- A positive amount rotates left, a negative one rotates right.
- Rotating by the value's width gives the value back, so only the amount
  modulo the width matters: any amount, however large, is allowed.
- N if the result's top bit is set, Z if it is zero, V cleared. C receives
  the last bit rotated out, which is also where it lands: the result's
  lowest bit after a left rotate, its top bit after a right one. C is
  cleared only for an amount of 0: after a whole number of turns it still
  holds the last bit rotated out.

### ROTLC

ROTLC (rotate left through carry) works as ROTL, with the same operands and
traps, but **C** takes part as one more bit above the value's top bit, so
the value and C form a ring of width + 1 bits (17 or 33):

- A left rotate moves the top bit into C and C into bit 0; a right rotate
  moves bit 0 into C and C into the top bit.
- Only the amount modulo width + 1 matters. An amount of 0, or a whole
  number of turns, leaves the value and C as they were.
- N if the result's top bit is set, Z if it is zero, V cleared, C the bit
  left in it.

A run of ROTLC by 1 (or −1) moves a bit from one item to the next, so
values wider than a double word can be shifted a word or double word at a
time.

### AND, OR, XOR

Bitwise logic on integers, with ADD's operands and width rules: a word
source is sign-extended into a double word destination, and a double word
source into a word destination is a type error. N and Z come from the
result; V and C are cleared. A float operand is a type error. On a trap the
stack is unchanged.

### INC, DEC, COM, NEG

Each replaces the top item with a result of the same type:

| | Integer (word, double word) | Float |
|---|---|---|
| INC | value + 1; flags as ADD | value + 1.0 |
| DEC | value − 1; flags as SUB | value − 1.0 |
| COM | bitwise NOT; V and C cleared | −value − 1.0 |
| NEG | 0 − value; flags as SUB | sign flipped |

- N and Z always come from the result. For floats V and C are cleared.
- NEG sets V for the most negative integer (which is its own negative), and
  sets C only for 0.
- INC, DEC and COM on a float round and raise exceptions as a float ADD
  does ([section 8](#8-floating-point)). NEG only flips the sign bit, also of
  a NaN, and raises no exception.
- The float form of COM keeps the integer identity NOT x = −x − 1.
- Any other type is a type error. On a trap the stack is unchanged.

### CMP

CMP compares the next item down (the destination) with the popped source,
then pops the destination too, so both operands are gone and only the
flags remain. Types, promotion and type errors work as for ADD and SUB,
except that CMP also takes two character slices. On a trap the flags N, Z, V
and C are unchanged, and so is the stack, apart from the restart index
described below.

- Integers: the flags are exactly those of SUB.
- Floats: an IEEE comparison, not a subtraction (so ∞ compares equal to ∞,
  and large values cannot overflow):
  - N: destination < source. Z: equal (+0 and −0 are equal).
  - V: unordered (either operand is a NaN). C: cleared.
  - Only a signalling NaN raises an exception (invalid), which takes trap
    10 if unmasked.
- BCD slices: see [packed BCD instructions](#packed-bcd-instructions).
- Character slices: the strings they point to are compared character by
  character, as unsigned 8-bit numbers, and the first difference decides.
  If one string is the start of the other, the shorter is less.
  - N: destination < source. Z: equal (same length and characters). V and C:
    cleared, so use the signed branches (BLSS, BGEQ, ...); the unsigned ones
    mean nothing here.
  - Nothing past the first difference is read, so only memory up to there
    has to be present. If the lengths differ, that alone does not decide the
    order, so the characters are still compared.
  - This is a [long instruction](#long-instructions): an interrupt or a page
    fault part way through leaves a restart index, the number of characters
    already found equal, on the stack above the slices.
  - With PSW.IP set, CMP pops that index and compares from there. It is a
    type error, which leaves the stack and IP unchanged, if the top item is
    not a word or the two items below it are not character slices. The index
    is not checked: if it is past the end of a string, the lengths decide.

### TST

TST pops one number and sets the flags from it. On a trap the stack is
unchanged.

- Integers (word, double word): N if negative, Z if zero; V and C cleared.
- Floats: compared with zero as CMP compares floats: N if negative, Z if
  +0 or −0, V if a NaN, C cleared. A signalling NaN raises invalid (trap 10
  if unmasked).
- A BCD slice: N and Z from the number it points to; V and C cleared.
- Any other type (an activation or interrupt record, a character slice) is
  a type error.

## 11. Not yet defined

- Instructions for:
  - loading SP, FP and SSEL directly
  - compare-and-swap
  - unsigned division (DIV and RMD are signed)
  - working on the characters of a character slice, other than CMP, ADD,
    the moves, FILL, GETC, PUTC, TAKE, DROP, SCAN and SEEK
- Starting secondary CPUs; inter-processor interrupts.
- Hardware multitasking.
- Recovering a double-faulted CPU.
