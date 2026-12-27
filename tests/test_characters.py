"""
Tests for character slices: MKCS (60), LD type 5, CMP, and the instructions that handle a
slice as a stack value or reject it.
"""

import random

from acr200 import *
from test_decimal import AREA_WORDS, BELOW, FILLER, FILLER_TAG, Case, slice_load_cases

OPCODE_MAKE_SLICE = 0x60
OPCODE_COMPARE = 0x8F
OPCODE_STORE_BY_POINTER = 0x03
TAG_CHARACTER_SLICE = 5
TRAP_PAGE_NOT_PRESENT = 2
TRAP_SLICE_BOUNDS = 13
AREA = 0x3000
OTHER_AREA = 0x4000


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
    # Two-operand arithmetic, logic, CMP and shifts; CMP takes two slices
    for opcode in [*range(0x8A, 0x91), *range(0x92, 0x98)]:
        pairs = [[value, value], [value, word(1)], [word(1), value], [value, Value(6, [0, 0])], [Value(6, [0, 0]), value]]
        for operands in pairs[1:] if opcode == OPCODE_COMPARE else pairs:
            cases.append(Case(f"{opcode:X} on {operands}", opcode, operands, trap=TRAP_TYPE_ERROR))
    return cases


def load_cases():
    value = character_slice(0x123456, 0xABCD, 1)
    value.words[1] |= 0xFD00  # the reserved bits are kept too
    return slice_load_cases(value, 5)


def string_image(text, base_character):
    """Memory holding `text`, with 0xEE in the bytes that do not belong to it."""
    data = b"\xEE" * base_character + text
    data += b"\xEE" * (len(data) % 2)
    image = [(data[index] << 8 | data[index + 1], FILLER_TAG) for index in range(0, len(data), 2)]
    return image + [(0xEEEE, FILLER_TAG)] * (AREA_WORDS - len(image))


def compare_flags(destination, source):
    return (int(destination < source), int(destination == source), 0, 0)  # bytes compare as CMP does


def compare_case(destination, source, destination_base=0, source_base=0, addresses=(AREA, OTHER_AREA), **options):
    values = [character_slice(address, len(text), base) for address, text, base in
              zip(addresses, (destination, source), (destination_base, source_base))]
    for value in values:
        value.words[1] |= 0xFD00  # reserved bits are ignored
    areas = {addresses[0]: string_image(destination, destination_base),
             addresses[1]: string_image(source, source_base)}
    if "trap" not in options:
        options.update(after=[BELOW], flags=compare_flags(destination, source))
    return Case(f"CMP {destination[:20]}/{destination_base} {source[:20]}/{source_base}", OPCODE_COMPARE,
                [BELOW] + values, areas=areas, **options)


def compare_cases():
    generator = random.Random(60)
    texts = [b"", b"a", b"b", b"ab", b"abc", b"abd", b"abcd", b"Abcd", b"\0", b"\x7F", b"\x80", b"\xFF", b"a\0", b"a\xEE"]
    pairs = [(first, second) for first in texts for second in texts]
    for _ in range(60):
        first = bytes(generator.choice(b"\0a\xFF") for _ in range(generator.randrange(1, 19)))
        second = bytearray(first[:generator.randrange(len(first) + 1)] if generator.random() < 0.5 else first)
        if second and generator.random() < 0.7:
            second[generator.randrange(len(second))] = generator.choice(b"\0a\xFF")
        pairs.append((first, bytes(second)))
    cases = [compare_case(first, second, first_base, second_base)
             for first, second in pairs for first_base in (0, 1) for second_base in (0, 1)]

    # Across a 64K boundary the address carries into the selector.
    for second in (b"abcdefgh", b"abcdefgz"):
        cases.append(compare_case(b"abcdefgh", second, 1, 0, addresses=(0x1FFFE, 0x2FFFF)))

    # Overlapping strings, and the longest length: memory is 0 apart from what the case deposits.
    for first, second, flags in ((character_slice(0x20000, 0xFFFF, 1), character_slice(0x30000, 0xFFFF), (0, 1, 0, 0)),
                                 (character_slice(0x20000, 0xFFFE), character_slice(0x20001, 0xFFFF), (1, 0, 0, 0))):
        cases.append(Case(f"CMP {first} {second}", OPCODE_COMPARE, [BELOW, first, second], [BELOW], flags))
    last = 0x20000 + 0x7FFF  # holds the last character of a string of 65535, and one byte after it
    for value, flags in ((0x00FF, (0, 1, 0, 0)), (0x0100, (0, 0, 0, 0))):
        cases.append(Case(f"CMP last word {value:04X}", OPCODE_COMPARE,
                          [BELOW, character_slice(0x20000, 0xFFFF), character_slice(0x30000, 0xFFFF)], [BELOW], flags,
                          setup=[f"d 0x{last:X} 0x{value:04X}"]))

    # A string that runs into a missing page faults only if CMP gets that far.
    directory, table, present = 0x50, 0x51, 0x8000
    setup = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}"]
    setup += [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0x30, 0x40, 0xFF)]
    paged = {"psw": PSW_SUPERVISOR | PSW_FLAGS | 0x0020, "setup": setup}
    edge = 0x30FE
    for addresses in ((edge, OTHER_AREA), (OTHER_AREA, edge)):
        cases.append(compare_case(b"abcdef", b"abcdef", addresses=addresses, trap=TRAP_PAGE_NOT_PRESENT,
                                  fault_address=0x3100, **paged))
        cases.append(compare_case(b"abcdef", b"abczzz", addresses=addresses, **paged))
        cases.append(compare_case(b"abcd", b"abcd", addresses=addresses, **paged))
    return cases


def main():
    binary = binary_from_arguments()
    report = Report("characters")
    cases = make_slice_cases() + stack_overflow_cases() + stack_value_cases() + load_cases() + compare_cases()
    for case, result in zip(cases, run_cases(binary, [case.commands for case in cases])):
        problems = case.problems(result)
        report.check(case.name, not problems, "; ".join(problems))
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
