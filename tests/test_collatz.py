"""
Tests the Collatz example (examples/collatz.ini) for every n from 0 to 65535.

The procedure's deposit commands are read from the example itself, so the
test follows any change to it. A driver program calls it once for each n and
stores each count in a table at 02:0000 through IX, so one run of the
machine covers all 65536 arguments; the table is then compared with counts
worked out in Python.
"""

import pathlib

from acr200 import *

EXAMPLE = pathlib.Path(__file__).resolve().parent.parent / "examples" / "collatz.ini"
PROCEDURE_ADDRESS = 0x300
TABLE_SEGMENT = 2
ARGUMENT_COUNT = 0x10000

OPCODE_LOAD_ZERO_WORD = 0xD0
OPCODE_LOAD_WORD_FROM_FRAME = 0x20  # LD mode 4 (SSEL:FP + disp), type word
OPCODE_CALL_FROM_STACK = 0x42
OPCODE_STORE_THROUGH_INDEX = 0x01   # ST mode 1: ISEL:IX, then IX += size
OPCODE_INCREMENT = 0x82
OPCODE_BRANCH_IF_NOT_EQUAL = 0x53


def procedure_commands():
    """The example's deposits into the procedure, from 00:0300 up."""
    commands = []
    for line in EXAMPLE.read_text().splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[0] == "d" and int(parts[1], 16) >= PROCEDURE_ADDRESS:
            commands.append(line)
    return commands


def driver():
    """
    n = 0; do { table[n] = collatz(n); n = n + 1 } while n != 0 (it wraps
    after FFFF). The count goes to ISEL:IX, which then moves on by a word.
    """
    loop = ([OPCODE_LOAD_ZERO_WORD,                 # the result slot          [slot, n]
             OPCODE_LOAD_WORD_FROM_FRAME, 0x7F]     # n, from FP-1; FP is 0    [n, slot, n]
            + word(PROCEDURE_ADDRESS).push_syllables()
            + [OPCODE_CALL_FROM_STACK,              #                          [count, n]
               OPCODE_STORE_THROUGH_INDEX,          # table[n] = count         [n]
               OPCODE_INCREMENT])                   # n + 1; Z when it wraps to 0
    loop_length = len(loop) + 2                     # with the branch back
    return ([OPCODE_LOAD_ZERO_WORD]                 # n = 0                    [n]
            + loop
            + [OPCODE_BRANCH_IF_NOT_EQUAL] + encode_displacement(-loop_length)
            + [OPCODE_HALT])


def collatz_steps(n):
    """How many applications of the Collatz function take n to 1 (0 for n = 0 or 1)."""
    steps = 0
    while n > 1:
        n = 3 * n + 1 if n % 2 else n // 2
        steps += 1
    return steps


def main():
    binary = binary_from_arguments()
    table_start = TABLE_SEGMENT << 16
    table_end = table_start + ARGUMENT_COUNT - 1
    commands = (["reset"] + procedure_commands() + deposit_syllables(PROGRAM_ADDRESS, driver())
                + [f"d isel {TABLE_SEGMENT}", "d ix 0", f"go 0x{PROGRAM_ADDRESS:X}",
                   f"e sp 0x{table_start:X}-0x{table_end:X}"])
    result = run_commands(binary, commands)

    report = Report("collatz")
    # Only the driver's n is left on the stack (it has wrapped to 0): every call
    # removed its argument and the driver stored every result.
    report.check("the stack is balanced", result.registers.get("sp") == 0xFFFF,
                 f"sp {result.registers.get('sp')}, want FFFF")
    for n in range(ARGUMENT_COUNT):
        expected = word(collatz_steps(n)).memory_image()[0]
        got = result.memory.get(table_start + n)
        report.check(f"collatz({n})", got == expected, f"got {got}, want {expected}")
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
