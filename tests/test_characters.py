"""
Tests for character slices: MKCS (60), LD type 5, and the instructions that handle a
slice as a stack value or reject it.
"""

from acr200 import *
from test_decimal import AREA_WORDS, BELOW, FILLER, FILLER_TAG, Case, slice_load_cases

OPCODE_MAKE_SLICE = 0x60
OPCODE_STORE_BY_POINTER = 0x03
TAG_CHARACTER_SLICE = 5
TRAP_PAGE_NOT_PRESENT = 2
TRAP_SLICE_BOUNDS = 13
AREA = 0x3000


def character_slice(address, length, base_character=0):
    return Value(TAG_CHARACTER_SLICE, [address & 0xFFFF, base_character << 9 | address >> 16, length])


def make_slice_cases():
    cases = []
    lengths = [(word(length), length) for length in (0, 1, 32, 0x7FFF, 0x8000, 0xFFFF)]
    lengths += [(double_word(length), length) for length in (0, 0x8000, 0xFFFF)]
    # Near pointers use ISEL; the top 8 bits of a far pointer are ignored.
    pointers = [(word(0x1234), 0x051234), (word(0xFFFF), 0x05FFFF), (double_word(0xFF071234), 0x071234),
                (double_word(0x00FFFFFF), 0xFFFFFF)]
    for length_value, length in lengths:
        for pointer, address in pointers:
            for psw in (PSW_SUPERVISOR, PSW_SUPERVISOR | PSW_FLAGS):
                cases.append(Case(f"MKCS {pointer} {length_value}", OPCODE_MAKE_SLICE, [BELOW, pointer, length_value],
                                  [BELOW, character_slice(address, length)], psw=psw, setup=["d isel 5"]))
    for length in (0x10000, 0x80000000, 0xFFFFFFFF):
        for pointer in (word(1), double_word(1)):
            cases.append(Case(f"MKCS {pointer} length {length:X}", OPCODE_MAKE_SLICE,
                              [BELOW, pointer, double_word(length)], trap=TRAP_SLICE_BOUNDS,
                              fault_address=STACK_END - 4 - len(pointer.words)))
    for wrong in (float32(1.0), character_slice(AREA, 1), Value(6, [0, 0]), Value(9, [0])):
        cases.append(Case(f"MKCS length {wrong}", OPCODE_MAKE_SLICE, [word(1), wrong], trap=TRAP_TYPE_ERROR))
        cases.append(Case(f"MKCS pointer {wrong}", OPCODE_MAKE_SLICE, [wrong, word(1)], trap=TRAP_TYPE_ERROR))
    return cases


def stack_overflow_cases():
    """The operands start a page and the page below is missing: only a slice longer than they are faults."""
    directory, table, present = 0x50, 0x51, 0x8000
    setup = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}"]
    setup += [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0xFF)]
    virtual = PSW_SUPERVISOR | PSW_FLAGS | 0x0020
    cases = []
    for operands, slice_value in (([word(0x1234), word(7)], None),
                                  ([word(0x1234), double_word(7)], character_slice(0x1234, 7)),
                                  ([double_word(0x51234), word(7)], character_slice(0x51234, 7))):
        below = [word(number) for number in range(0x100 - sum(len(value.words) for value in operands))]
        trap = TRAP_PAGE_NOT_PRESENT if slice_value is None else None
        cases.append(Case(f"MKCS at the start of a page {operands}", OPCODE_MAKE_SLICE, below + operands,
                          None if trap else below + [slice_value], trap=trap,
                          fault_address=0xFEFF if trap else None, psw=virtual, setup=setup))
    return cases


def stack_value_cases():
    value = character_slice(0x123456, 0xABCD, 1)
    filler = [(FILLER, FILLER_TAG)] * AREA_WORDS
    cases = [
        Case("CPY", 0x80, [BELOW, value], [BELOW, value, value]),
        Case("DLT", 0x81, [BELOW, value], [BELOW]),
        Case("CPYP", 0x87, [BELOW, value], [BELOW, value, BELOW, value]),
        Case("DLTP", 0x88, [BELOW, value, word(1)], [BELOW]),
        Case("SWP", 0x89, [BELOW, value], [value, BELOW]),
        Case("ST", OPCODE_STORE_BY_POINTER, [value, word(AREA)], [], areas={AREA: filler},
             areas_after={AREA: value.memory_image() + filler[3:]}),
    ]
    # INC, DEC, COM, NEG, TST and the conversions
    for opcode in [*range(0x82, 0x87), *range(0xC8, 0xD0)]:
        cases.append(Case(f"{opcode:X} on a slice", opcode, [BELOW, value], trap=TRAP_TYPE_ERROR))
    # Two-operand arithmetic, logic, CMP and shifts
    for opcode in [*range(0x8A, 0x91), *range(0x92, 0x98)]:
        for operands in ([value, value], [value, word(1)], [word(1), value]):
            cases.append(Case(f"{opcode:X} on {operands}", opcode, operands, trap=TRAP_TYPE_ERROR))
    return cases


def load_cases():
    value = character_slice(0x123456, 0xABCD, 1)
    value.words[1] |= 0xFD00  # the reserved bits are kept too
    return slice_load_cases(value, 5)


def main():
    binary = binary_from_arguments()
    report = Report("characters")
    cases = make_slice_cases() + stack_overflow_cases() + stack_value_cases() + load_cases()
    for case, result in zip(cases, run_cases(binary, [case.commands for case in cases])):
        problems = case.problems(result)
        report.check(case.name, not problems, "; ".join(problems))
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
