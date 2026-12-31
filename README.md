# ACR 200

An emulator for a 16-bit, tagged-memory, stack-oriented minicomputer. The
architecture defined so far is described in
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md); the instruction set is in
`src/isa.c`.

## Building and running

    git clone --recursive git@github.com:vmlinuz719/acr200.git
    cd acr200
    make
    ./acr200 [configuration-file]

Berkeley SoftFloat is a git submodule; in a clone made without
`--recursive`, fetch it with `git submodule update --init`.

Requires a C11 compiler and POSIX threads (developed on Linux with gcc).
`make` also builds Berkeley SoftFloat (`third_party/berkeley-softfloat-3`,
BSD 3-clause) for IEEE floating point; `make distclean` cleans both. For a
host other than x86-64 Linux, set `SOFTFLOAT_PLATFORM` to one of the
directories in `third_party/berkeley-softfloat-3/build` (and drop
`-DLITTLEENDIAN` from the Makefile on a big-endian host).

The configuration file is executed like `do <file>`, then commands are read
from the prompt. Type `help` for the command list. While the machine runs,
keystrokes go to the console TTY; **Ctrl-E** returns to the prompt.

## Assembler

`asm/acr200.asm` defines the instruction set for
[customasm](https://github.com/hlorenzi/customasm), an assembler for
user-defined instruction sets (Apache License 2.0; not included). Install
version 0.14 or later from its releases page, or with
`cargo install --git https://github.com/hlorenzi/customasm --tag v0.14.2`. Then

    customasm examples/fib.asm -f binary -o fib.bin

writes an image starting at address 0, for the emulator's
`loadb fib.bin` and `run 0x100`. `-f annotated -p` prints a listing instead,
and `-f symbols -p` the labels. A program starts with

```
#include "../asm/acr200.asm"    ; relative to the source file
#addr at(0x100)                 ; continue at word address 0100
```

Mnemonics are those of [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md). The
operands are:

| Instruction | Operands |
|---|---|
| `ST`, `LDW`, `LDL`, `LDSF`, `LDDF`, `LDEF`, `LDCS`, `LDPS`, `LDA` | `(IX)+` (`(IX)` for LDA), `IX[TOS]` (popped index), `(TOS)` (popped pointer), `FP+4`, `(FP+3)+2` (2 words past the pointer at FP+3), `IX+100`, `[label]` (PC-relative); only LDA has `SP-2` |
| `BR`, `BEQL`, ... | A label |
| `SOBGTR`, `AOBLEQ` | Counter and label: `SOBGTR FP+3, loop` |
| `LDCW`, `LDCL` | A number, or `&label` for a label's word address (`LDCW` takes its low 16 bits) |
| `LDCSF`, `LDCDF`, `LDCEF` | A decimal number in quotes, correctly rounded: `LDCDF "-1.5e-3"`; or a bit pattern: `LDCSF bits 0x7fc00000` |
| `RETDL`, `CALLF`, `ADDSD` | A number: `RETDL 0`, `CALLF 2080`, `ADDSD -4` |
| `DW`, `DL`, `DSF`, `DDF`, `DEF` | Constants in memory, with the operands of `LDCW` to `LDCEF`; one per line, word-aligned |
| `DCS` | A string in memory, word-aligned: `DCS "hello"`. A 0 byte follows an odd length |
| `DPS` | A signed packed BCD number in memory, word-aligned, and its length in digits, 0-31: `DPS "-123", 5` |
| `DCSL` | A character slice in memory, word-aligned: `DCSL &text, 5` is the address and length in characters |
| `DPSL` | A BCD slice in memory, word-aligned: `DPSL &number, 5` is the address and length in digits |

- **customasm counts in syllables**: a label's value is twice its word
  address, and offsets inside `[label+2]` or `&label+2` are syllables too,
  so those name the next word. Displacements such as `FP+4` are in words.
- To address data relative to IX, subtract word addresses: after `LDCL &table`
  and `POPX`, `LDW IX+word(entry)-word(table)` loads the word at `entry`.
- `LDCS` and `LDPS` load what `DCSL` and `DPSL` make: the slices, not the
  text or number itself. For example, this fills a field with a name,
  right-aligned after spaces:

  ```
      LDCS [field]
      LDCS [name_slice]
      LDCW " "
      MOVCRP
      HLT

  NAME = "bob"
  #align 16
  field:      DCSL &buffer, 20
  name_slice: DCSL &name, $strlen(NAME)
  name:       DCS NAME
  buffer:     #res 20
  ```

- The slices may start in the second syllable of a word: `DCSL &text+1, 4`
  leaves out the first character, and `DPSL &number+1, 3` the first 2
  digits. A slice starting at base digit 1 or 3 has to be written with `DW`.
- Strings are UTF-8, so a character outside ASCII counts as two or more in
  `$strlen` and in slices. Write a quote as `\x22`. `$strlen("")` is 1 in
  customasm; `string_length("")` is 0.
- Put `#align 16` before procedures that are called and before data; a
  misaligned `&label`, `[label]` or `DW` is an error. A `[label]` further
  on in the program needs the `#align 16` even if it would happen to be
  aligned without it; otherwise customasm may report that it is misaligned
  or that the encoding "did not converge".
- The shorter displacement is chosen automatically, except that a forward
  distance of exactly 63 may get the longer one.
- Labels starting with `.` are local to the label before them. Numbers are
  decimal unless written `0x..`. See
  [customasm's documentation](https://github.com/hlorenzi/customasm/wiki)
  for its directives (`#d`, `#res`, `#fn`, `#if`, ...).

## Loading programs

| Command | File |
|---------|------|
| `loadb <file> [address]` | Raw bytes in code order: the first byte is the high byte (first syllable) of the word at the address (default 0) |
| `loads <file>` | Motorola S-records (S19, S28 or S37) |
| `load <file> [address]` | Raw words, **low** byte first |

Addresses on the command line are physical word addresses. S-records hold
**byte** addresses, so the word at `0300` is at S-record address `0600`; a
word that is only half covered keeps its other byte. The start address in an
S-record file is printed but not used: start the program with `run <address>`.
`loadb` and `loads` check the whole file first and leave memory unchanged if
anything is wrong. Everything loaded is tagged 0 (word).

## Testing

    make test

builds the emulator and runs every suite in `tests/` (needs Python 3). Each
suite drives the emulator through its console (usually a fresh emulator per
case), checks the results against a reference written in Python, and
prints a summary line; `make test` fails if any case does. A single suite runs with
`python3 tests/test_operations.py ./acr200`.

| Suite | Covers |
|-------|--------|
| `test_operations.py` | Stack, arithmetic, logic, shifts and rotates (`80`-`90`, `92`-`97`) on every type, flags, type errors, divide by zero |
| `test_multiply_add.py` | FMAD: integers, special values, and random floats in every rounding mode against an exact reference |
| `test_branches.py` | BR and the conditional branches against all 16 flag combinations |
| `test_loops.py` | SOBGTR and AOBLEQ: counters, displacements, flags, branching |
| `test_conversions.py` | CVTW to CVTEF: truncation, saturation, rounding, exceptions, the floating-point trap |
| `test_decimal.py` | Packed BCD slices: MKPS, MOVC, MOVCL, MOVCLP, MOVCR, MOVCRP, FILL, GETC, PUTC, TAKE, DROP, CVTD, LD, arithmetic, CMP, TST, CVTW and CVTL against Python integers, invalid digits, faults |
| `test_characters.py` | Character slices: MKCS, LD, CMP, ADD, MOVC, MOVCL, MOVCLP, MOVCR, MOVCRP, FILL, GETC, PUTC, TAKE, DROP, SCAN and SEEK against Python byte strings, overlapping moves, stack instructions and ST on them, type errors, faults, resuming CMP, the moves, FILL, SCAN and SEEK after page faults and clock and disk interrupts |
| `test_fibonacci.py` | The example in `examples/fib.ini`, for n = 0 to 47 |
| `test_collatz.py` | The example in `examples/collatz.ini`, for every n from 0 to 65535 |
| `test_records.py` | SPLTR, MKR and MKIR: round trips, returning through a made record, type errors, privilege, faults |
| `test_stack_pointer.py` | ADDS and ADDSD: amounts, wrapping, type errors, locals in a procedure |
| `test_index_register.py` | POPX, POPXS, PSHX, PSHXL and PSHXS: every type, faults, flags, saving and moving ISEL:IX |
| `test_control_registers.py` | The MCR, PSW, PDR, CGTR and ISSEL:ISP instructions (`98`-`9F`, `A8`-`AF`) and FLSHPG: every type, privilege, faults, the reset state, rounding and masks, starting a user program, holding off an interrupt, turning on paging, switching page directories, what flushes the TLB |
| `test_terminal.py` | The console terminal: waiting for READY, characters lost without it, transmit interrupts, `step`, input and Ctrl-E |
| `test_addressing.py` | Mode 5 (through a pointer in the frame) of ST, LD and LDA: near and far pointers, wrapping, type errors, faults; LDA of an SP-relative address |
| `test_loader.py` | `loadb` and `loads`: byte order, odd lengths, S19/S28/S37, malformed files, memory limits |
| `test_assembler.py` | `asm/acr200.asm`: every instruction and operand form, float, string, BCD and slice constants, errors, the examples. Skipped unless customasm is on the PATH or named by `CUSTOMASM` |
| `test_interrupt_stack.py` | Traps (including divide by zero), system calls, hardware interrupts, nested traps, double faults, and every opcode that traps entering its handler cleanly |

`tests/acr200.py` holds the shared helpers: typed values, program building,
running the emulator and parsing what it prints.

## Source layout

| File | Contents |
|------|----------|
| `src/main.c` | Entry point: runs the configuration file, if given, then console commands from stdin |
| `src/acr200.h` | Basic types, architectural constants, tags, `WORD_BIT()` |
| `src/tags.c` | Tag names and the sizes of the values they mark |
| `src/floats.c` | IEEE float values in memory (x87 layout for float80) to and from SoftFloat types |
| `src/float80_multiply_add.c` | Fused multiply-add for float80, which SoftFloat lacks |
| `src/activation.c` | Activation and interrupt record layouts (pack and unpack) |
| `src/characters.c` | Character string slice layout |
| `src/decimal.c` | Packed BCD slices and signed decimal arithmetic |
| `src/memory.c` | Physical memory (word + tag in one atomic cell), I/O page dispatch, DMA, compare-and-swap |
| `src/mmu.c` | Two-level page translation and per-CPU TLB |
| `src/cpu.c` | CPU state, instruction cycle, CPU threads, memory access through the MMU |
| `src/isa.c` | Instruction set, trap and interrupt entry |
| `src/interrupt.c` | Interrupt controller and routing between CPUs |
| `src/device.c` | Common device interface, registry, I/O page map, device threads |
| `src/machine.c` | The machine as a whole: run/stop control, breakpoints |
| `src/console.c` | simh-style command interpreter, terminal handling |
| `src/loader.c` | Loading raw binary and Motorola S-record files into memory |
| `src/util.c` | Small helpers shared by the console and the devices |
| `src/devices/` | Console TTY, real-time clock, block disk |
| `asm/acr200.asm` | The instruction set for the customasm assembler |

## Architecture

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Examples

- [examples/hello.asm](examples/hello.asm): prints "Hello World"; the comment
  at the top says how to assemble and run it.
- [examples/hello_irq.asm](examples/hello_irq.asm): prints "Hello, world!",
  sending each character from the terminal's interrupt handler.
- [examples/append.asm](examples/append.asm): builds a string from parts with
  ADD, then prints it.
- [examples/split.asm](examples/split.asm): splits a string into words with SCAN
  and SEEK, and prints each on its own line.
- [examples/fib.md](examples/fib.md): a Fibonacci procedure, runnable with
  `./acr200 examples/fib.ini` (source: `examples/fib.asm`).
- [examples/collatz.md](examples/collatz.md): counts the Collatz steps from
  an unsigned word to 1, runnable with `./acr200 examples/collatz.ini`
  (source: `examples/collatz.asm`).

## Emulator notes

- Each CPU and each device that needs one (clock, disk, and TTY input and
  output separately) runs in its own thread. Threads are created by
  `go`/`run` and joined when the machine stops. Device timing uses host real
  time.
- `go` resumes CPU 0 after a HLT; `step` runs one CPU in the console
  thread, with devices not running, except that TTY output appears at once.
- A string CMP, ADD, move (`62`-`66`), FILL, SCAN or SEEK looks for interrupts,
  from any device, after every 64 characters. One that is interrupted and resumed
  counts as more than one instruction, and a breakpoint on it stops the CPU
  again when it resumes.
- In the source, `WORD_BIT(n)` turns an architectural bit number (bit 0 =
  MSB) into a mask.

## Devices

Defaults (changeable with `set <device> address=... level=... vector=...`):

| Device | Registers | Level | Vector |
|--------|-----------|-------|--------|
| `tty0` console terminal | `FF000`-`FF003` | 4 | `0040` |
| `rtc0` real-time clock | `FF010`-`FF013` | 6 | `0044` |
| `disk0` block disk | `FF020`-`FF025` | 5 | `0048` |

Register layouts are documented at the top of each file in `src/devices/`.

To add a device: write a `*_create()` function that fills in a
`device_operations_t` and calls `device_allocate()`, then register it in
`create_standard_devices()` in `src/machine.c`.

## License

The ACR 200 emulator is released under the MIT License (see [LICENSE](LICENSE)).
Berkeley SoftFloat, in `third_party/berkeley-softfloat-3`, keeps its own
BSD 3-clause license.
