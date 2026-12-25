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
| `test_decimal.py` | Packed BCD slices: MKPS, CVTD, LD, arithmetic, CMP, TST, CVTW and CVTL against Python integers, invalid digits, faults |
| `test_fibonacci.py` | The example in `examples/fib.ini`, for n = 0 to 47 |
| `test_collatz.py` | The example in `examples/collatz.ini`, for every n from 0 to 65535 |
| `test_records.py` | SPLTR, MKR and MKIR: round trips, returning through a made record, type errors, privilege, faults |
| `test_stack_pointer.py` | ADDS and ADDSD: amounts, wrapping, type errors, locals in a procedure |
| `test_loader.py` | `loadb` and `loads`: byte order, odd lengths, S19/S28/S37, malformed files, memory limits |
| `test_interrupt_stack.py` | Traps (including divide by zero), system calls, hardware interrupts, nested traps and double faults |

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

## Architecture

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Examples

- [examples/fib.md](examples/fib.md): a Fibonacci procedure, runnable with
  `./acr200 examples/fib.ini`.
- [examples/collatz.md](examples/collatz.md): counts the Collatz steps from
  an unsigned word to 1, runnable with `./acr200 examples/collatz.ini`.

## Emulator notes

- Each CPU and each device that needs one (TTY input, clock, disk) runs in
  its own thread. Threads are created by `go`/`run` and joined when the
  machine stops. Device timing uses host real time.
- `go` resumes CPU 0 after a HLT; `step` runs one CPU in the console
  thread, with devices not running.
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
