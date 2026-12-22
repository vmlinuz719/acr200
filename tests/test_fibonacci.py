"""
Tests the Fibonacci example (examples/fib.ini) for n = 0 to 47.

The procedure's deposit commands are read from the example itself, so the
test follows any change to it. Each case calls it with a different
argument from its own caller, then checks the double word result left on
the stack.
"""

import pathlib

from acr200 import *

EXAMPLE = pathlib.Path(__file__).resolve().parent.parent / "examples" / "fib.ini"
PROCEDURE_ADDRESS = 0x300
LARGEST_ARGUMENT = 47  # fib(47) is the largest that fits in 32 bits

OPCODE_LOAD_ZERO_DOUBLE_WORD = 0xD1
OPCODE_CALL_FROM_STACK = 0x42


def procedure_commands():
    """The example's deposits into the procedure, from 00:0300 up to its caller at 00:0100."""
    commands = []
    for line in EXAMPLE.read_text().splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[0] == "d" and int(parts[1], 16) >= PROCEDURE_ADDRESS:
            commands.append(line)
    return commands


def caller(argument):
    """LDZL (the result slot); LDCW argument; LDCW 0300; CALLS; HLT."""
    return ([OPCODE_LOAD_ZERO_DOUBLE_WORD]
            + word(argument).push_syllables()
            + word(PROCEDURE_ADDRESS).push_syllables()
            + [OPCODE_CALL_FROM_STACK, OPCODE_HALT])


def main():
    binary = binary_from_arguments()
    procedure = procedure_commands()
    command_lists = []
    for argument in range(LARGEST_ARGUMENT + 1):
        command_lists.append(["reset"] + procedure + deposit_syllables(PROGRAM_ADDRESS, caller(argument))
                             + [f"go 0x{PROGRAM_ADDRESS:X}", "e sp 0xFFFE-0xFFFF"])
    results = run_cases(binary, command_lists)

    report = Report("fibonacci")
    current, following = 0, 1
    for argument, result in zip(range(LARGEST_ARGUMENT + 1), results):
        expected = double_word(current).memory_image()
        got = result.words(0xFFFE, 0xFFFF)
        passed = got == expected and result.registers.get("sp") == 0xFFFE
        report.check(f"fib({argument})", passed, f"got {describe_image(got)} sp {result.registers.get('sp')}, "
                                                 f"want {describe_image(expected)}")
        current, following = following, current + following
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
