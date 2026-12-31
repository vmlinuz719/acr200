"""
Tests for addressing mode 5 of ST, LD and LDA, which goes through a pointer kept in the frame, and
for the SP-relative LDA (48). The other modes are covered by the tests of the instructions.
"""

from acr200 import *
from test_decimal import AREA_WORDS, BELOW, FILLER, FILLER_TAG, Case

STORE, LOAD, LOAD_ADDRESS, LOAD_STACK_ADDRESS = 0x05, 0x28, 0x4D, 0x48
TRAP_PAGE_NOT_PRESENT = 2
TRAP_READ_ONLY = 4
AREA = 0x3000
PSW_VIRTUAL_MEMORY = 0x0020
CHARACTER_SLICE = Value(5, [0x1234, 0x0056, 7])
BCD_SLICE = Value(6, [0x1234, 0x0456])
VALUES = [word(0x1234), double_word(0x12345678), float32(1.5), float64(-2.5), Value(TAG_FLOAT_80, [1, 2, 3, 4, 5]),
          CHARACTER_SLICE, BCD_SLICE]  # in the order of LD's type codes
FILLED = [(FILLER, FILLER_TAG)] * AREA_WORDS


def displacements(first, second):
    return encode_displacement(first) + encode_displacement(second)


def area_with(value, position, tags=True):
    """The area with a value in it; a load must not look at its tags."""
    image = value.memory_image() if tags else [(number, TAG_WORD) for number in value.words]
    return FILLED[:position] + image + FILLED[position + len(image):]


def pointer_cases():
    """The three instructions through near and far pointers, at several distances from FP and from the target."""
    cases = []
    target = AREA + 4
    for selector in (0, 2):
        area = selector << 16 | AREA
        for second in (0, 3, -5, 63, 64, -64, -65, 0x1000, -0x1000):
            base = (selector << 16 | target) - second
            for pointer in (word(base & 0xFFFF), double_word(base), double_word(0xAB000000 | base)):
                slot = STACK_END - len(pointer.words)  # the pointer is the first item on the stack
                for first in (0, 3, -2, 64, -65):
                    setup = [f"d fp 0x{slot - first & 0xFFFF:X}", f"d isel {selector}", "d ix 0x4567"]
                    name = f"({pointer} at FP{first:+d}){second:+d}"
                    operands = displacements(first, second)
                    for type_code, value in enumerate(VALUES):
                        cases.append(Case(f"ST {value} {name}", [STORE] + operands, [pointer, BELOW, value], [pointer, BELOW],
                                          areas={area: FILLED}, areas_after={area: area_with(value, 4)}, setup=setup,
                                          index=0x4567))
                        cases.append(Case(f"LD type {type_code} {name}", [LOAD + type_code] + operands, [pointer, BELOW],
                                          [pointer, BELOW, value], areas={area: area_with(value, 4, tags=False)},
                                          setup=setup, index=0x4567))
                    cases.append(Case(f"LDA {name}", [LOAD_ADDRESS] + operands, [pointer, BELOW],
                                      [pointer, BELOW, double_word(selector << 16 | target)], setup=setup, index=0x4567))
    return cases


def edge_cases():
    cases = []
    # The sum carries into and borrows from the selector, and wraps at 24 bits.
    for selector, pointer, second, address in (
            (2, word(0xFFFF), 1, 0x030000), (2, word(0), -1, 0x01FFFF), (0, double_word(0x02FFFF), 2, 0x030001),
            (0, double_word(0xFFFFFF), 1, 0), (0, word(0), -1, 0xFFFFFF)):
        slot = STACK_END - len(pointer.words)
        cases.append(Case(f"LDA ({pointer}){second:+d}, ISEL {selector}", [LOAD_ADDRESS] + displacements(0, second), [pointer],
                          [pointer, double_word(address)], setup=[f"d fp 0x{slot:X}", f"d isel {selector}"]))
    # FP + dispA wraps at 16 bits.
    cases.append(Case("LDW through a pointer at F-10", [LOAD] + displacements(-0x10, 1), [word(AREA)],
                      [word(AREA), word(7)], areas={AREA: area_with(word(7), 1)}, setup=["d fp 0x000F"]))
    cases.append(Case("LDW through a pointer at FFF0+F", [LOAD, 0x0F, 1], [word(AREA)], [word(AREA), word(7)],
                      areas={AREA: area_with(word(7), 1)}, setup=["d fp 0xFFF0"]))
    # ST may overwrite the pointer it goes through.
    cases.append(Case("ST over its own pointer", [STORE, 0, 0], [double_word(0xFFFE), double_word(5)], [double_word(5)],
                      setup=["d fp 0xFFFE"]))

    # A pointer of another type is a type error with its own address, and so is storing a record.
    for wrong in (float32(1.0), float64(1.0), CHARACTER_SLICE, BCD_SLICE, Value(7, [0, 0, 0]), Value(9, [0])):
        slot = STACK_END - len(wrong.words)
        for name, opcode in (("ST", STORE), ("LD", LOAD), ("LDA", LOAD_ADDRESS)):
            cases.append(Case(f"{name} through {wrong}", [opcode, 2, 1], [wrong, BELOW], trap=TRAP_TYPE_ERROR,
                              fault_address=slot, setup=[f"d fp 0x{slot - 2:X}"]))
    cases.append(Case("ST of a record", [STORE, 0, 0], [word(AREA), Value(7, [0, 0, 0])], trap=TRAP_TYPE_ERROR,
                      fault_address=STACK_END - 4, areas={AREA: FILLED}, setup=["d fp 0xFFFF"]))

    # LDA SP+d: SP as it was before the push, wrapping within SSEL.
    for displacement, address in ((0, 0xFFFD), (2, 0xFFFF), (3, 0), (-1, 0xFFFC), (100, 0x61), (-100, 0xFF99)):
        cases.append(Case(f"LDA SP{displacement:+d}", [LOAD_STACK_ADDRESS] + encode_displacement(displacement),
                          [BELOW, word(1)], [BELOW, word(1), double_word(address)], setup=["d isel 9", "d ix 0x4567"],
                          index=0x4567))
    return cases


def fault_cases():
    """The page of the pointer, of the target or of the pushed value is missing or read-only: nothing changes."""
    directory, table, present, read_only = 0x50, 0x51, 0x8000, 0x2000

    def setup(frame, pages, locked=()):
        return ([f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}", f"d fp 0x{frame:X}"]
                + [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in pages]
                + [f"d 0x{(table << 8) + page:X} 0x{present | read_only | page:X}" for page in locked])

    psw = PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY
    cases = []
    for name, opcode in (("ST", STORE), ("LDL", LOAD + 1), ("LDA", LOAD_ADDRESS)):
        cases.append(Case(f"{name} without the pointer's page", [opcode, 3, 0], [BELOW], trap=TRAP_PAGE_NOT_PRESENT,
                          fault_address=0x4003, setup=setup(0x4000, (0x01, 0x30, 0xFF)), psw=psw))
    pointer, edge = word(0x30FD), 0x30F0
    for name, opcode in (("ST", STORE), ("LDL", LOAD + 1)):  # a double word at 30FF: its second half is missing
        cases.append(Case(f"{name} without the target's page", [opcode, 0, 2], [pointer, BELOW], areas={edge: FILLED},
                          trap=TRAP_PAGE_NOT_PRESENT, fault_address=0x3100, setup=setup(0xFFFF, (0x01, 0x30, 0xFF)),
                          psw=psw))
    cases.append(Case("ST to a read-only page", [STORE, 0, 2], [pointer, BELOW], areas={edge: FILLED}, trap=TRAP_READ_ONLY,
                      fault_address=0x30FF, setup=setup(0xFFFF, (0x01, 0xFF), (0x30, 0x31)), psw=psw))
    cases.append(Case("LDL from a read-only page", [LOAD + 1, 0, 2], [word(AREA)], [word(AREA), double_word(0x12345678)],
                      areas={AREA: area_with(double_word(0x12345678), 2)}, setup=setup(0xFFFF, (0x01, 0xFF), (0x30,)),
                      psw=psw))
    full = [word(number) for number in range(0xFF)] + [word(AREA)]  # the stack page is full; the pointer is on top
    for name, opcode in (("LDL", LOAD + 1), ("LDA", LOAD_ADDRESS)):
        cases.append(Case(f"{name} without room for the result", [opcode, 0, 0], full, areas={AREA: FILLED},
                          trap=TRAP_PAGE_NOT_PRESENT, fault_address=0xFEFE, setup=setup(0xFF00, (0x01, 0x30, 0xFF)),
                          psw=psw))
    return cases


def main():
    binary = binary_from_arguments()
    report = Report("addressing")
    cases = pointer_cases() + edge_cases() + fault_cases()
    for case, result in zip(cases, run_cases(binary, [case.commands for case in cases])):
        problems = case.problems(result)
        report.check(case.name, not problems, "; ".join(problems))
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
