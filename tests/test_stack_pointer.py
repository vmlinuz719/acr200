"""
Tests for ADDS (A0) and ADDSD (A1), which add to the stack pointer.

Each case runs one instruction and checks SP, the flags, the next code
address and that the stack memory was not written. A last case reserves
locals in a procedure and returns.
"""

from acr200 import *

OPCODE_ADD_TO_SP = 0xA0
OPCODE_ADD_DISPLACEMENT_TO_SP = 0xA1

START = 0x8000
WINDOW = 8  # words examined on each side of the starting SP
AMOUNTS = [0, 1, -1, 5, -5, 63, 64, -64, -65, 255, -256, 16383, -16384]


def make_case(name, syllables, top_image, expected_sp, start=START, trap=None, flags=PSW_FLAGS):
    """(name, commands, check): `top_image` is deposited at the starting SP."""
    first = start - WINDOW
    image = [(0x1100 + index, TAG_FLOAT_32) for index in range(2 * WINDOW)]
    image[WINDOW:WINDOW + len(top_image)] = top_image
    psw = PSW_SUPERVISOR | flags
    commands = (["reset"] + deposit_memory_image(first, image) + deposit_syllables(PROGRAM_ADDRESS, syllables)
                + [f"d sp 0x{start:X}", f"d psw 0x{psw:X}", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 1",
                   "e sp psw", f"e 0x{first:X}-0x{first + len(image) - 1:X}"])
    location = syllable_location(0 if trap is not None else len(syllables))

    def check(result):
        found = []
        if result.trap != trap:
            found.append(f"trap {result.trap}, want {trap}")
        if result.registers.get("sp") != expected_sp & 0xFFFF:
            found.append(f"sp {result.registers.get('sp')}, want {expected_sp & 0xFFFF}")
        if result.registers["psw"] & PSW_FLAGS != flags:
            found.append(f"psw {result.registers['psw']:04X}, want flags {flags:X}")
        if result.stopped_at != location:
            found.append(f"stopped at {result.stopped_at}, want {location}")
        if result.words(first, first + len(image) - 1) != image:
            found.append("stack memory changed")
        return found

    return name, commands, check


def cases():
    found = []
    for start in (START, 0x0010, 0xFFF0):  # the last two wrap for large amounts
        for amount in AMOUNTS:
            for flags in (0, PSW_FLAGS):
                found.append(make_case(f"ADDSD {amount} at {start:X}",
                                       [OPCODE_ADD_DISPLACEMENT_TO_SP] + encode_displacement(amount), [],
                                       start + amount, start=start, flags=flags))
                for value in (word(amount), double_word(amount)):
                    found.append(make_case(f"ADDS {value} at {start:X}", [OPCODE_ADD_TO_SP], value.memory_image(),
                                           start + len(value.words) + amount, start=start, flags=flags))
    # Only the low word of a double word matters.
    found.append(make_case("ADDS 0x7654FFFE", [OPCODE_ADD_TO_SP], double_word(0x7654FFFE).memory_image(), START))
    # A small amount in the two-syllable encoding.
    found.append(make_case("ADDSD -4, long form", [OPCODE_ADD_DISPLACEMENT_TO_SP, 0xFF, 0xFC], [], START - 4))
    for value in (float32(1.0), float64(1.0), float80(1.0), Value(5, [0]), Value(6, [0, 0]),
                  Value(TAG_ACTIVATION_RECORD, [0, 0, 0]), Value(TAG_INTERRUPT_RECORD, [0] * 6), Value(9, [0]),
                  Value(TAG_CONTINUATION, [0])):
        found.append(make_case(f"ADDS tag {value.tag}", [OPCODE_ADD_TO_SP], value.memory_image(), START,
                               trap=TRAP_TYPE_ERROR))
    return found


def procedure_case():
    """A procedure reserves 4 words, sets one, copies it to another, and returns."""
    procedure = 0x200
    caller = word(procedure).push_syllables() + [0x42, OPCODE_HALT]      # CALLS
    body = ([OPCODE_ADD_DISPLACEMENT_TO_SP] + encode_displacement(-4)    # 4 words of locals
            + word(7).push_syllables() + [0x04] + encode_displacement(-1)   # ST FP-1
            + [0x20] + encode_displacement(-1) + [0x04] + encode_displacement(-4)  # LD FP-1, ST FP-4
            + [0x40])                                                    # RET
    commands = (["reset"] + deposit_syllables(PROGRAM_ADDRESS, caller) + deposit_syllables(procedure, body)
                + [f"d sp 0x{START:X}", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 7", "e sp",
                   f"e 0x{START - 7:X}-0x{START - 4:X}", "step 1", "e sp"])

    def check(result):
        locals_image = result.words(START - 7, START - 4)
        in_procedure = "cpu0 sp: 7FF9" in result.text  # 3 words of activation record and 4 of locals
        passed = (locals_image[0] == (7, 0) and locals_image[3] == (7, 0) and in_procedure
                  and result.registers["sp"] == START and result.stopped_at == syllable_location(4))
        return [] if passed else [result.text]

    return "locals in a procedure", commands, check


def main():
    binary = binary_from_arguments()
    report = Report("stack pointer")
    all_cases = cases() + [procedure_case()]
    for (name, _, check), result in zip(all_cases, run_cases(binary, [commands for _, commands, _ in all_cases])):
        problems = check(result)
        report.check(name, not problems, "; ".join(problems))
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
