"""
Tests for packed BCD slices: MKPS (61), MOVC (62), MOVCL (63), MOVCLP (64), MOVCR (65), MOVCRP (66), FILL (67), GETC (68), PUTC (69), TAKE (6A), DROP (6B), CVTD (CF), LD type 6, and CMP, TST, CVTW, CVTL,
ADD, SUB, MUL, DIV and RMD on slices.

Most cases deposit numbers in memory and slices on the stack, run one
instruction, and compare the numbers, the stack, SP and the flags with a
reference using Python integers. The words around each number are filled with
a pattern, which must survive. A trap must leave everything as it was.
"""

import random

from acr200 import *

OPCODE_MAKE_SLICE = 0x61
OPCODE_MOVE = 0x62
OPCODE_MOVE_LEFT = 0x63
OPCODE_MOVE_PAD = 0x64
OPCODE_MOVE_RIGHT = 0x65
OPCODE_MOVE_RIGHT_PAD = 0x66
OPCODE_FILL = 0x67
OPCODE_GET = 0x68
OPCODE_PUT = 0x69
OPCODE_TAKE = 0x6A
OPCODE_DROP = 0x6B
OPCODE_COPY = 0x80
OPCODE_TEST = 0x86
OPCODE_COMPARE = 0x8F
OPCODE_CONVERT_WORD = 0xC8
OPCODE_CONVERT_LONG = 0xCA
OPCODE_CONVERT_DECIMAL = 0xCF
ARITHMETIC = {"ADD": 0x8A, "SUB": 0x8B, "MUL": 0x90, "DIV": 0x92, "RMD": 0x93}

TAG_CHARACTER_SLICE = 5
TAG_BCD_SLICE = 6
TRAP_READ_ONLY = 4
TRAP_INVALID_DECIMAL = 12
TRAP_SLICE_BOUNDS = 13

SOURCE = 0x3000
DESTINATION = 0x4000
AREA_WORDS = 10           # more than any number touches
FILLER = 0x7E57           # memory around the numbers
FILLER_TAG = TAG_FLOAT_32  # shows which words were written: those become tag 0
BELOW = double_word(0xDEADBEEF)
MAXIMUM_DIGITS = 31


def bcd_slice(address, base_digit, length):
    return Value(TAG_BCD_SLICE, [address & 0xFFFF, length << 10 | base_digit << 8 | address >> 16])


def number_nibbles(number, length, sign=None):
    digits = [int(digit) for digit in str(abs(number)).zfill(length)] if length else []
    assert len(digits) == length
    return digits + [sign if sign is not None else 0xD if number < 0 else 0xC]


def area_image(nibbles, base_digit, written_tag=FILLER_TAG):
    """(word, tag) pairs of an area holding `nibbles`, with filler around them."""
    text = f"{FILLER:04X}" * AREA_WORDS
    packed = "".join(f"{nibble:X}" for nibble in nibbles)
    text = text[:base_digit] + packed + text[base_digit + len(packed):]
    touched = (base_digit + len(nibbles) + 3) // 4
    return [(int(text[4 * index:4 * index + 4], 16), written_tag if index < touched else FILLER_TAG)
            for index in range(AREA_WORDS)]


class Operand:
    """A number in memory and the slice that points to it."""

    def __init__(self, number, length, base_digit=0, sign=None, nibbles=None):
        self.number = number
        self.length = length
        self.base_digit = base_digit
        self.nibbles = nibbles if nibbles is not None else number_nibbles(number, length, sign)

    def slice_at(self, address):
        return bcd_slice(address, self.base_digit, self.length)

    def image(self):
        return area_image(self.nibbles, self.base_digit)

    def image_after(self, number):
        return area_image(number_nibbles(number, self.length), self.base_digit, TAG_WORD)


class Case:
    def __init__(self, name, opcode, before, after=None, flags=None, trap=None, fault_address=None,
                 areas=(), areas_after=None, psw=PSW_SUPERVISOR | PSW_FLAGS, setup=(), index=0):
        """`opcode` may be a list of syllables; `flags` None means unchanged; `areas`
        maps addresses to memory images; `index` is the final ISEL:IX."""
        syllables = opcode if isinstance(opcode, list) else [opcode]
        self.index = index
        self.name = name
        self.trap = trap
        self.fault_address = fault_address
        self.before = stack_image(before)
        self.after = self.before if after is None else stack_image(after)
        self.start = STACK_END - len(self.before)
        self.final = STACK_END - len(self.after)
        self.areas = dict(areas)
        self.areas_after = {**self.areas, **(areas_after or {})}
        self.flags = flags if flags is not None else tuple(psw >> bit & 1 for bit in (3, 2, 1, 0))
        self.commands = ["reset"] + deposit_memory_image(self.start, self.before)
        for address, image in self.areas.items():
            self.commands += deposit_memory_image(address, image)
        self.commands += deposit_syllables(PROGRAM_ADDRESS, syllables) + list(setup)
        self.commands += [f"d sp 0x{self.start & 0xFFFF:X}", f"d psw 0x{psw:X}", f"d pc 0x{PROGRAM_ADDRESS:X}",
                          "step 1", "e sp psw ix", "d psw 0x80"]
        lowest = min(self.start, self.final)
        if lowest < STACK_END:
            self.commands.append(f"e 0x{lowest:X}-0xFFFF")
        for address in self.areas:
            self.commands.append(f"e 0x{address:X}-0x{address + AREA_WORDS - 1:X}")

    def problems(self, result):
        found = []
        if result.trap != self.trap:
            found.append(f"trap {result.trap}, want {self.trap}")
        if self.fault_address is not None and f"at address {self.fault_address:06X})" not in result.text:
            found.append(f"fault address is not {self.fault_address:06X}: {result.text}")
        if result.registers.get("sp") != self.final & 0xFFFF:
            found.append(f"sp {result.registers.get('sp')}, want {self.final & 0xFFFF}")
        if result.registers.get("ix") != self.index:
            found.append(f"ix {result.registers.get('ix')}, want {self.index}")
        if result.flags() != self.flags:
            found.append(f"flags {result.flags()}, want {self.flags}")
        image = result.words(self.final, STACK_END - 1)
        if image != self.after:
            found.append(f"stack {describe_image(image)}, want {describe_image(self.after)}")
        for address, expected in self.areas_after.items():
            image = result.words(address, address + AREA_WORDS - 1)
            if image != expected:
                found.append(f"{address:X}: {describe_image(image)}, want {describe_image(expected)}")
        return found


def keep_low_digits(number, length):
    """The number stored for a result, and whether it overflowed."""
    kept = abs(number) % 10 ** length
    return (-kept if number < 0 else kept), kept != abs(number)


def truncated_quotient(dividend, divisor):
    quotient = abs(dividend) // abs(divisor)
    return -quotient if (dividend < 0) != (divisor < 0) else quotient


def compute(name, destination, source):
    if name == "ADD":
        return destination + source
    if name == "SUB":
        return destination - source
    if name == "MUL":
        return destination * source
    quotient = truncated_quotient(destination, source)
    return quotient if name == "DIV" else destination - quotient * source


def arithmetic_case(name, destination, source):
    source_slice = source.slice_at(SOURCE)
    destination_slice = destination.slice_at(DESTINATION)
    areas = {SOURCE: source.image(), DESTINATION: destination.image()}
    before = [BELOW, destination_slice, source_slice]
    title = f"{destination.number}/{destination.length} {name} {source.number}/{source.length}"
    if name in ("DIV", "RMD") and source.number == 0:
        return Case(title, ARITHMETIC[name], before, areas=areas, trap=TRAP_DIVIDE_BY_ZERO,
                    fault_address=STACK_END - 6)
    stored, overflow = keep_low_digits(compute(name, destination.number, source.number), destination.length)
    return Case(title, ARITHMETIC[name], before, [BELOW, destination_slice],
                (int(stored < 0), int(stored == 0), int(overflow), 0), areas=areas,
                areas_after={DESTINATION: destination.image_after(stored)})


def compare_case(destination, source):
    return Case(f"{destination.number} CMP {source.number}", OPCODE_COMPARE,
                [BELOW, destination.slice_at(DESTINATION), source.slice_at(SOURCE)], [BELOW],
                (int(destination.number < source.number), int(destination.number == source.number), 0, 0),
                areas={SOURCE: source.image(), DESTINATION: destination.image()})


def move_case(destination, source):
    slices = [operand.slice_at(address) for operand, address in ((destination, DESTINATION), (source, SOURCE))]
    areas = {SOURCE: source.image(), DESTINATION: destination.image()}
    title = f"MOVC {source.number}/{source.length} to {destination.length} digits"
    if source.length > destination.length:  # whatever the number
        return Case(title, OPCODE_MOVE, [BELOW] + slices, areas=areas, trap=TRAP_SLICE_BOUNDS,
                    fault_address=STACK_END - 6)
    return Case(title, OPCODE_MOVE, [BELOW] + slices, [BELOW, slices[0]], areas=areas,
                areas_after={DESTINATION: destination.image_after(source.number)})


def move_part_flags(destination, source, psw):
    """(N, Z, V, C): Z if the digits copied fill the destination, V if some were cut off; N and C are kept."""
    return (psw >> 3 & 1, int(source.length >= destination.length), int(source.length > destination.length), psw & 1)


def move_left_case(destination, source, padding=None):
    """
    MOVCL: the first digits are replaced, the others kept, and the sign copied, unless the
    result is zero. With `padding`, a word, MOVCLP: the others become its last digit.
    """
    slices = [operand.slice_at(address) for operand, address in ((destination, DESTINATION), (source, SOURCE))]
    count = min(source.length, destination.length)
    psw = PSW_SUPERVISOR | (PSW_FLAGS if (source.length + destination.base_digit) % 2 else 0)
    nibbles = source.nibbles[:count] + destination.nibbles[count:-1]
    if padding is not None:
        nibbles[count:] = [padding & 0xF] * (destination.length - count)
    minus = source.nibbles[-1] in (0xB, 0xD) and any(nibbles)
    return Case(f"MOVCL {source.nibbles} to {destination.nibbles}, padding {padding}",
                OPCODE_MOVE_LEFT if padding is None else OPCODE_MOVE_PAD,
                [BELOW] + slices + ([] if padding is None else [word(padding)]),
                [BELOW, slices[0]], move_part_flags(destination, source, psw), psw=psw,
                areas={SOURCE: source.image(), DESTINATION: destination.image()},
                areas_after={DESTINATION: area_image(nibbles + [0xD if minus else 0xC], destination.base_digit, TAG_WORD)})


def move_right_case(destination, source, padding=None):
    """MOVCR, or MOVCRP with `padding`: as move_left_case(), but the last digits are replaced."""
    slices = [operand.slice_at(address) for operand, address in ((destination, DESTINATION), (source, SOURCE))]
    count = min(source.length, destination.length)
    psw = PSW_SUPERVISOR | (PSW_FLAGS if (source.length + destination.base_digit) % 2 else 0)
    others = destination.nibbles[:destination.length - count]
    if padding is not None:
        others = [padding & 0xF] * len(others)
    nibbles = others + source.nibbles[source.length - count:-1]
    minus = source.nibbles[-1] in (0xB, 0xD) and any(nibbles)
    return Case(f"MOVCR {source.nibbles} to {destination.nibbles}, padding {padding}",
                OPCODE_MOVE_RIGHT if padding is None else OPCODE_MOVE_RIGHT_PAD,
                [BELOW] + slices + ([] if padding is None else [word(padding)]),
                [BELOW, slices[0]], move_part_flags(destination, source, psw), psw=psw,
                areas={SOURCE: source.image(), DESTINATION: destination.image()},
                areas_after={DESTINATION: area_image(nibbles + [0xD if minus else 0xC], destination.base_digit, TAG_WORD)})


def fill_cases():
    """FILL: every digit becomes the padding's low 4 bits, and the sign plus, whatever was there."""
    cases = []
    for length in range(MAXIMUM_DIGITS + 1):
        for base_digit in range(4):
            for old in ([9] * length + [0xD], [0xF] * length + [0]):  # the second is not a valid number
                for padding in (0, 5, 9, 0xFFF7):
                    destination = Operand(None, length, base_digit, nibbles=old)
                    slice_value = destination.slice_at(DESTINATION)
                    image = area_image([padding & 0xF] * length + [0xC], base_digit, TAG_WORD)
                    cases.append(Case(f"FILL {old}/{base_digit} with {padding:X}", OPCODE_FILL,
                                      [BELOW, slice_value, word(padding)], [BELOW, slice_value],
                                      areas={DESTINATION: destination.image()}, areas_after={DESTINATION: image},
                                      psw=PSW_SUPERVISOR | (PSW_FLAGS if padding else 0)))
    for padding in (0xA, 0xF, 0x123B):
        for length in (0, 8):
            destination = Operand(0, length)
            cases.append(Case(f"FILL {length} digits with {padding:X}", OPCODE_FILL,
                              [destination.slice_at(DESTINATION), word(padding)],
                              areas={DESTINATION: destination.image()}, trap=TRAP_INVALID_DECIMAL,
                              fault_address=STACK_END - 3))
    decimal = bcd_slice(SOURCE, 0, 3)
    for operands in ([decimal, decimal], [decimal, double_word(1)], [decimal, float32(1.0)], [word(1), word(1)],
                     [double_word(1), word(1)], [float32(1.0), word(1)]):
        cases.append(Case(f"FILL on {operands}", OPCODE_FILL, operands, trap=TRAP_TYPE_ERROR))
    return cases


def get_cases():
    """GETC: the first digit is pushed, and the slice starts at the next one. Z means it was the last."""
    cases = []
    digits = [9, 0, 1, 8, 2, 7, 3, 6, 4, 5] * 3 + [9]
    for base_digit in range(4):
        for length in (1, 2, 3, 4, 5, 8, 31):
            for address in (SOURCE, 0x1FFFF):  # the second: the address may carry into the selector
                operand = Operand(None, length, base_digit, nibbles=digits[:length] + [0xD])
                for taken in range(length):
                    def slice_from(first):
                        position = base_digit + first
                        return bcd_slice(address + position // 4, position % 4, length - first)
                    before = slice_from(taken)
                    before.words[1] |= 0x8000  # the reserved bit is ignored, and cleared
                    for others in (0, 1):  # N, V and C are not changed
                        cases.append(Case(f"GETC of digit {taken} of {length}/{base_digit} at {address:X}", OPCODE_GET,
                                          [BELOW, before], [BELOW, slice_from(taken + 1), word(digits[taken])],
                                          (others, int(taken == length - 1), others, others),
                                          areas={address: operand.image()},
                                          psw=PSW_SUPERVISOR | (PSW_FLAGS if others else 0)))
    for base_digit in range(4):
        empty = Operand(None, 0, base_digit, nibbles=[0xC])
        cases.append(Case(f"GETC of no digits/{base_digit}", OPCODE_GET, [BELOW, empty.slice_at(SOURCE)],
                          areas={SOURCE: empty.image()}, trap=TRAP_SLICE_BOUNDS, fault_address=STACK_END - 4))
        for bad in range(0xA, 0x10):
            operand = Operand(None, 2, base_digit, nibbles=[bad, 1, 0xC])
            cases.append(Case(f"GETC of digit {bad:X}/{base_digit}", OPCODE_GET, [BELOW, operand.slice_at(SOURCE)],
                              areas={SOURCE: operand.image()}, trap=TRAP_INVALID_DECIMAL, fault_address=SOURCE))
            # Neither the next digit nor the sign is looked at.
            operand = Operand(None, 2, base_digit, nibbles=[7, bad, 0])
            cases.append(Case(f"GETC before digit {bad:X}/{base_digit}", OPCODE_GET, [operand.slice_at(SOURCE)],
                              [bcd_slice(SOURCE + (base_digit + 1) // 4, (base_digit + 1) % 4, 1), word(7)],
                              (1, 0, 1, 1),
                              areas={SOURCE: operand.image()}))
    return cases


def put_cases():
    """PUTC: the first digit is replaced, nothing else, and the slice starts at the next one."""
    cases = []
    for base_digit in range(4):
        for length in (1, 2, 3, 4, 5, 31):
            for address in (DESTINATION, 0x1FFFF):
                for position in range(length):
                    for others, value in ((0, position % 10), (1, 0xFFF0 | 9 - position % 10)):
                        def slice_from(first):
                            digit = base_digit + first
                            return bcd_slice(address + digit // 4, digit % 4, length - first)
                        old = [0xF] * length + [0]  # neither the other digits nor the sign need be valid
                        new = old[:position] + [value & 0xF] + old[position + 1:]
                        before_image = area_image(old, base_digit)
                        written = (base_digit + position) // 4
                        after_image = [(number, TAG_WORD if index == written else FILLER_TAG)
                                       for index, (number, _) in enumerate(area_image(new, base_digit))]
                        before = slice_from(position)
                        before.words[1] |= 0x8000
                        cases.append(Case(f"PUTC of {value:X} at digit {position} of {length}/{base_digit}", OPCODE_PUT,
                                          [BELOW, before, word(value)], [BELOW, slice_from(position + 1)],
                                          (others, int(position == length - 1), others, others),
                                          areas={address: before_image}, areas_after={address: after_image},
                                          psw=PSW_SUPERVISOR | (PSW_FLAGS if others else 0)))
    number = Operand(12, 2)
    for value in range(0xA, 0x10):
        cases.append(Case(f"PUTC of digit {value:X}", OPCODE_PUT, [BELOW, number.slice_at(DESTINATION), word(value)],
                          areas={DESTINATION: number.image()}, trap=TRAP_INVALID_DECIMAL, fault_address=STACK_END - 5))
    for value in (1, 0xF):  # no room is reported before a bad digit
        cases.append(Case(f"PUTC of {value:X} to no digits", OPCODE_PUT, [BELOW, bcd_slice(DESTINATION, 1, 0), word(value)],
                          areas={DESTINATION: number.image()}, trap=TRAP_SLICE_BOUNDS, fault_address=STACK_END - 4))
    return cases


def take_cases():
    """TAKE: only the length of the slice changes. Memory is not accessed: the address is missing."""
    cases = []
    for length in (0, 1, 5, 31):
        for new_length in (0, 1, 4, 5, 6, 31, 32, 0xFFFF, 0x10000, 0x80000000):
            for count in [word(new_length)] * (new_length <= 0xFFFF) + [double_word(new_length)]:
                before = bcd_slice(0xABCDEF, 3, length)
                before.words[1] |= 0x8000
                if new_length > length:
                    cases.append(Case(f"TAKE {count} of {length} digits", OPCODE_TAKE, [BELOW, before, count],
                                      trap=TRAP_SLICE_BOUNDS, fault_address=STACK_END - 4 - len(count.words)))
                    continue
                for psw in (PSW_SUPERVISOR, PSW_SUPERVISOR | PSW_FLAGS):
                    cases.append(Case(f"TAKE {count} of {length} digits", OPCODE_TAKE, [BELOW, before, count],
                                      [BELOW, bcd_slice(0xABCDEF, 3, new_length)], psw=psw))
    return cases


def drop_cases():
    """DROP: the slice starts that many digits later. What is left is a number, which CVTL can read."""
    cases = []
    for base_digit in range(4):
        for length in (0, 1, 5, 31):
            for address in (0xABCDEF, 0x1FFFF, 0xFFFFFF):  # memory is not accessed; the address wraps
                for count in range(length + 1):
                    before, start = bcd_slice(address, base_digit, length), base_digit + count
                    before.words[1] |= 0x8000
                    after = bcd_slice((address + start // 4) & 0xFFFFFF, start % 4, length - count)
                    for value in (word(count), double_word(count)):
                        cases.append(Case(f"DROP {value} of {length}/{base_digit}", OPCODE_DROP, [BELOW, before, value],
                                          [BELOW, after], psw=PSW_SUPERVISOR | (PSW_FLAGS if count % 2 else 0)))
            for value in (word(length + 1), word(0xFFFF), double_word(0x10000), double_word(0x80000000)):
                cases.append(Case(f"DROP {value} of {length}/{base_digit}", OPCODE_DROP,
                                  [BELOW, bcd_slice(SOURCE, base_digit, length), value], trap=TRAP_SLICE_BOUNDS,
                                  fault_address=STACK_END - 4 - len(value.words)))
    return cases


def check_drop_leaves_a_number(binary, report):
    for number in (-12345, 12345):
        for base_digit in range(4):
            operand = Operand(number, 5, base_digit)
            for count in range(6):
                program = word(count).push_syllables() + [OPCODE_DROP, OPCODE_CONVERT_LONG]
                commands = (["reset"] + deposit_memory_image(SOURCE, operand.image())
                            + deposit_memory_image(0xFFFE, operand.slice_at(SOURCE).memory_image())
                            + deposit_syllables(PROGRAM_ADDRESS, program)
                            + ["d sp 0xFFFE", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 3", "e 0xFFFE-0xFFFF"])
                rest = 12345 % 10 ** (5 - count)
                want = double_word(-rest if number < 0 else rest).memory_image()
                got = run_commands(binary, commands).words(0xFFFE, 0xFFFF)
                report.check(f"DROP {count} of {number}/{base_digit}", got == want,
                             f"{describe_image(got)}, want {describe_image(want)}")


def one_operand_cases(operand):
    number = operand.number
    before = [BELOW, operand.slice_at(SOURCE)]
    areas = {SOURCE: operand.image()}
    cases = [Case(f"TST {number}", OPCODE_TEST, before, [BELOW],
                  (int(number < 0), int(number == 0), 0, 0), areas=areas)]
    for name, opcode, bits in (("CVTW", OPCODE_CONVERT_WORD, 16), ("CVTL", OPCODE_CONVERT_LONG, 32)):
        low_bits = number % (1 << bits)
        overflow = not -(1 << bits - 1) <= number < 1 << bits - 1
        cases.append(Case(f"{name} {number}", opcode, before, [BELOW, integer(low_bits, bits)],
                          negative_and_zero(low_bits, bits) + (int(overflow), 0), areas=areas))
    return cases


def convert_decimal_case(number, bits, destination):
    stored, overflow = keep_low_digits(number, destination.length)
    destination_slice = destination.slice_at(DESTINATION)
    return Case(f"CVTD {number} into {destination.length} digits", OPCODE_CONVERT_DECIMAL,
                [BELOW, destination_slice, integer(number, bits)], [BELOW, destination_slice],
                (int(stored < 0), int(stored == 0), int(overflow), 0), areas={DESTINATION: destination.image()},
                areas_after={DESTINATION: destination.image_after(stored)})


def random_operand(generator, maximum_length=MAXIMUM_DIGITS):
    length = generator.randint(0, maximum_length)
    number = generator.randrange(10 ** generator.randint(0, length))
    negative = generator.random() < 0.5
    sign = generator.choice([0xB, 0xD] if negative else [0xA, 0xC, 0xE, 0xF])
    return Operand(-number if negative else number, length, generator.randrange(4), sign)


def value_cases():
    generator = random.Random(200)
    nines = 10 ** MAXIMUM_DIGITS - 1
    edges = [Operand(0, 0), Operand(0, 0, sign=0xD), Operand(0, 3, sign=0xD), Operand(0, 3), Operand(1, 1),
             Operand(-1, 1), Operand(999, 3), Operand(-999, 3, 1), Operand(nines, MAXIMUM_DIGITS, 3),
             Operand(-nines, MAXIMUM_DIGITS, 3)]
    pairs = [(first, second) for first in edges for second in edges]
    pairs += [(random_operand(generator), random_operand(generator)) for _ in range(150)]
    # Short divisors and factors, so that quotients are long and products often fit.
    pairs += [(random_operand(generator), random_operand(generator, 8)) for _ in range(100)]

    cases = []
    for destination, source in pairs:
        cases += [arithmetic_case(name, destination, source) for name in ARITHMETIC]
        cases.append(compare_case(destination, source))
        garbage = Operand(None, destination.length, destination.base_digit,  # MOVC does not read the old number
                          nibbles=[0xF] * destination.length + [0])
        cases += [move_case(destination, source), move_case(source, destination), move_case(garbage, source)]
        cases += [move_left_case(destination, source), move_left_case(source, destination), move_left_case(garbage, source)]
        cases += [move_right_case(destination, source), move_right_case(source, destination), move_right_case(garbage, source)]
        for padding in (0, 7, 0xFFA9):  # only the last digit counts
            cases += [move_left_case(garbage, source, padding), move_left_case(source, destination, padding),
                      move_right_case(garbage, source, padding), move_right_case(source, destination, padding)]

    # Minus zero copied over the start of a number: the digits left alone decide whether the sign stays.
    for length in range(4):
        for number in (0, 5, 9000, 12345):
            for padding in (None, 0, 3):
                for make_case in (move_left_case, move_right_case):
                    cases.append(make_case(Operand(number, 6, 1), Operand(0, length, 2, sign=0xD), padding))

    singles = edges + [random_operand(generator) for _ in range(60)]
    for limit in (1 << 15, 1 << 16, 1 << 31, 1 << 32):
        for number in (limit - 1, limit, limit + 1):
            singles += [Operand(number, 12), Operand(-number, 12)]
    for operand in singles:
        cases += one_operand_cases(operand)

    for number, bits in ((0, 16), (7, 16), (-7, 16), (32767, 16), (-32768, 16), (100000, 32),
                         (2 ** 31 - 1, 32), (-2 ** 31, 32), (-100, 32)):
        for length in (0, 1, 2, 5, 10, 31):
            for base_digit in range(4):
                # CVTD does not read the old number, so it need not be valid.
                destination = Operand(0, length, base_digit, nibbles=[0xF] * length + [0])
                cases.append(convert_decimal_case(number, bits, destination))
    return cases


def make_slice_cases():
    cases = []
    lengths = [(word(length), length) for length in (0, 1, 31)] + [(double_word(31), 31)]
    pointers = [(word(0x1234), 0x051234), (double_word(0xFF071234), 0x071234)]
    for length_value, length in lengths:
        for pointer, address in pointers:
            cases.append(Case(f"MKPS {pointer} {length_value}", OPCODE_MAKE_SLICE, [BELOW, pointer, length_value],
                              [BELOW, bcd_slice(address, 0, length)], setup=["d isel 5"]))
    for length_value in (word(32), word(-1), double_word(32), double_word(0x10000), double_word(-1)):
        cases.append(Case(f"MKPS length {length_value}", OPCODE_MAKE_SLICE, [BELOW, word(0x1234), length_value],
                          trap=TRAP_SLICE_BOUNDS, fault_address=STACK_END - 3 - len(length_value.words)))
    for wrong in (float32(1.0), bcd_slice(SOURCE, 0, 1)):
        cases.append(Case(f"MKPS length {wrong}", OPCODE_MAKE_SLICE, [word(1), wrong], trap=TRAP_TYPE_ERROR))
        cases.append(Case(f"MKPS pointer {wrong}", OPCODE_MAKE_SLICE, [wrong, word(1)], trap=TRAP_TYPE_ERROR))
    return cases


def type_error_cases():
    decimal = bcd_slice(SOURCE, 0, 3)
    cases = []
    two_operand = {**ARITHMETIC, "CMP": OPCODE_COMPARE, "MOVC": OPCODE_MOVE, "MOVCL": OPCODE_MOVE_LEFT,
                   "MOVCLP": OPCODE_MOVE_PAD, "MOVCR": OPCODE_MOVE_RIGHT,
                   "MOVCRP": OPCODE_MOVE_RIGHT_PAD}
    for name, opcode in two_operand.items():
        for other in (word(1), double_word(1), float64(1.0), Value(TAG_CHARACTER_SLICE, [0])):
            cases.append(Case(f"{name} slice, tag {other.tag}", opcode, [decimal, other], trap=TRAP_TYPE_ERROR))
            cases.append(Case(f"{name} tag {other.tag}, slice", opcode, [other, decimal], trap=TRAP_TYPE_ERROR))
    for operands in ([decimal, decimal, double_word(1)], [decimal, decimal, float32(1.0)], [decimal, decimal, decimal],
                     [decimal, word(1), word(1)], [word(1), decimal, word(1)],
                     [Value(TAG_CHARACTER_SLICE, [SOURCE, 0, 1]), decimal, word(1)]):
        for opcode in (OPCODE_MOVE_PAD, OPCODE_MOVE_RIGHT_PAD):
            cases.append(Case(f"{opcode:X} on {operands}", opcode, operands, trap=TRAP_TYPE_ERROR))
    areas = {SOURCE: Operand(123, 3).image()}
    for opcode in (0x8C, 0x8D, 0x8E, 0x94):
        cases.append(Case(f"{opcode:X} on slices", opcode, [decimal, decimal], areas=areas, trap=TRAP_TYPE_ERROR))
    for opcode in (0x82, 0x83, 0x84, 0x85, 0xC9, 0xCB, 0xCC, 0xCD, 0xCE):
        cases.append(Case(f"{opcode:X} on a slice", opcode, [decimal], areas=areas, trap=TRAP_TYPE_ERROR))
    for below, top in ((decimal, float32(1.0)), (decimal, decimal), (word(1), word(1))):
        cases.append(Case(f"CVTD {below} {top}", OPCODE_CONVERT_DECIMAL, [below, top], trap=TRAP_TYPE_ERROR))
    return cases


def invalid_number_cases():
    good = Operand(12345678, 8, 2)
    # (nibbles, base digit, index of the word with the bad nibble)
    bad_numbers = [([1, 0xA, 3, 0xC], 0, 0), ([1, 2, 3, 9], 0, 0), ([1, 2, 3, 0], 1, 1),
                   ([1, 2, 3, 4, 5, 6, 0xF, 0xC], 2, 2), ([5], 3, 0)]
    cases = []
    for nibbles, base_digit, bad_word in bad_numbers:
        bad = Operand(None, len(nibbles) - 1, base_digit, nibbles=nibbles)
        for name, opcode in {**ARITHMETIC, "CMP": OPCODE_COMPARE}.items():
            for destination, source, address in ((bad, good, DESTINATION), (good, bad, SOURCE)):
                cases.append(Case(f"{name} with invalid number {nibbles}", opcode,
                                  [destination.slice_at(DESTINATION), source.slice_at(SOURCE)],
                                  areas={SOURCE: source.image(), DESTINATION: destination.image()},
                                  trap=TRAP_INVALID_DECIMAL, fault_address=address + bad_word))
        for name, opcode, padding in (("MOVC", OPCODE_MOVE, []), ("MOVCL", OPCODE_MOVE_LEFT, []),
                                      ("MOVCLP", OPCODE_MOVE_PAD, [word(0)]), ("MOVCR", OPCODE_MOVE_RIGHT, []),
                                      ("MOVCRP", OPCODE_MOVE_RIGHT_PAD, [word(0)])):
            cases.append(Case(f"{name} of invalid number {nibbles}", opcode,
                              [good.slice_at(DESTINATION), bad.slice_at(SOURCE)] + padding,
                              areas={SOURCE: bad.image(), DESTINATION: good.image()},
                              trap=TRAP_INVALID_DECIMAL, fault_address=SOURCE + bad_word))
        for opcode in (OPCODE_TEST, OPCODE_CONVERT_WORD, OPCODE_CONVERT_LONG):
            cases.append(Case(f"{opcode:X} on invalid number {nibbles}", opcode, [bad.slice_at(SOURCE)],
                              areas={SOURCE: bad.image()}, trap=TRAP_INVALID_DECIMAL,
                              fault_address=SOURCE + bad_word))
    # A padding digit above 9: the fault address is the padding's, on the stack. It need not be needed.
    for padding in (0xA, 0xF, 0x123B):
        for source in (Operand(1, 1), good):
            for opcode in (OPCODE_MOVE_PAD, OPCODE_MOVE_RIGHT_PAD):
                cases.append(Case(f"{opcode:X} with padding {padding:X}", opcode,
                                  [good.slice_at(DESTINATION), source.slice_at(SOURCE), word(padding)],
                                  areas={SOURCE: source.image(), DESTINATION: good.image()},
                                  trap=TRAP_INVALID_DECIMAL, fault_address=STACK_END - 5))
    return cases


def memory_cases():
    cases = []

    # The destination straddles two pages and the second is read-only.
    directory, table, present, read_only = 0x50, 0x51, 0x8000, 0x2000
    setup = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}"]
    for page, rights in ((0x01, 0), (0x30, 0), (0x40, 0), (0x41, read_only), (0xFF, 0)):
        setup.append(f"d 0x{(table << 8) + page:X} 0x{present | rights | page:X}")
    address = 0x40FE
    source, destination = Operand(-5, 1), Operand(123456789, 9)
    areas = {SOURCE: source.image(), address: destination.image()}
    virtual = PSW_SUPERVISOR | PSW_FLAGS | 0x0020
    for name, opcode in {**ARITHMETIC, "MOVC": OPCODE_MOVE, "MOVCL": OPCODE_MOVE_LEFT,
                         "MOVCR": OPCODE_MOVE_RIGHT}.items():
        cases.append(Case(f"{name} into a read-only page", opcode,
                          [destination.slice_at(address), source.slice_at(SOURCE)], areas=areas,
                          trap=TRAP_READ_ONLY, fault_address=0x4100, psw=virtual, setup=setup))
    for opcode in (OPCODE_MOVE_PAD, OPCODE_MOVE_RIGHT_PAD):
        cases.append(Case(f"{opcode:X} into a read-only page", opcode,
                          [destination.slice_at(address), source.slice_at(SOURCE), word(1)], areas=areas,
                          trap=TRAP_READ_ONLY, fault_address=0x4100, psw=virtual, setup=setup))
    cases.append(Case("FILL into a read-only page", OPCODE_FILL, [destination.slice_at(address), word(1)], areas=areas,
                      trap=TRAP_READ_ONLY, fault_address=0x4100, psw=virtual, setup=setup))
    cases.append(Case("CVTD into a read-only page", OPCODE_CONVERT_DECIMAL,
                      [destination.slice_at(address), word(1)], areas=areas,
                      trap=TRAP_READ_ONLY, fault_address=0x4100, psw=virtual, setup=setup))

    # A number that runs across a 64K boundary: the address carries into the selector.
    address = 0x1FFFE
    cases.append(Case("ADD across a 64K boundary", ARITHMETIC["ADD"],
                      [destination.slice_at(address), source.slice_at(SOURCE)], [destination.slice_at(address)],
                      (0, 0, 0, 0), areas=areas_at(source, destination, address),
                      areas_after={address: destination.image_after(123456784)}))

    # Both operands are the same number.
    for name, expected in (("ADD", 246), ("SUB", 0), ("MUL", 15129), ("DIV", 1), ("RMD", 0)):
        operand = Operand(123, 5, 1)
        same = operand.slice_at(SOURCE)
        cases.append(Case(f"{name} to itself", ARITHMETIC[name], [same, same], [same],
                          (0, int(expected == 0), 0, 0), areas={SOURCE: operand.image()},
                          areas_after={SOURCE: operand.image_after(expected)}))

    # Overlapping numbers: 123C at digit 0, moved to 4 digits that start at digit 1 of the same word.
    low = Operand(-123, 3, 0)
    cases.append(Case("MOVC to an overlapping number", OPCODE_MOVE, [bcd_slice(SOURCE, 1, 4), low.slice_at(SOURCE)],
                      [bcd_slice(SOURCE, 1, 4)], areas={SOURCE: low.image()},
                      areas_after={SOURCE: [(0x1012, TAG_WORD), (0x3D57, TAG_WORD)] + low.image()[2:]}))
    # MOVCR to 2 digits that start at digit 1 of the same word: 23, then the sign.
    cases.append(Case("MOVCR to an overlapping number", OPCODE_MOVE_RIGHT, [bcd_slice(SOURCE, 1, 2), low.slice_at(SOURCE)],
                      [bcd_slice(SOURCE, 1, 2)], flags=(1, 1, 1, 1), areas={SOURCE: low.image()},
                      areas_after={SOURCE: [(0x123D, TAG_WORD)] + low.image()[1:]}))
    # The same with MOVCL: the fourth digit, 7 of the filler, is left alone.
    cases.append(Case("MOVCL to an overlapping number", OPCODE_MOVE_LEFT, [bcd_slice(SOURCE, 1, 4), low.slice_at(SOURCE)],
                      [bcd_slice(SOURCE, 1, 4)], flags=(1, 0, 0, 1), areas={SOURCE: low.image()},
                      areas_after={SOURCE: [(0x1123, TAG_WORD), (0x7D57, TAG_WORD)] + low.image()[2:]}))

    # The slice is an ordinary stack value: copy it, and store it with its tags.
    value = bcd_slice(0x123456, 3, 31)
    cases.append(Case("CPY of a slice", OPCODE_COPY, [value], [value, value]))
    filler = [(FILLER, FILLER_TAG)] * AREA_WORDS
    cases.append(Case("ST of a slice", 0x03, [value, word(SOURCE)], [], areas={SOURCE: filler},
                      areas_after={SOURCE: value.memory_image() + filler[2:]}))
    return cases


def slice_load_cases(value, type_code):
    """LD of a slice in every mode, whatever the memory tags."""
    size = len(value.words)
    at = SOURCE + 2 * size
    filler = [(FILLER, FILLER_TAG)] * AREA_WORDS
    base = [f"d ix 0x{SOURCE:X}"]
    # mode: (operands on the stack, displacement syllables, setup, final IX)
    modes = {
        1: ([], [], [f"d ix 0x{at:X}"], at + size),
        2: ([word(2)], [], base, SOURCE),  # the index is scaled by the slice's size
        3: ([word(at)], [], [], 0),
        4: ([], encode_displacement(2 * size), [f"d fp 0x{SOURCE:X}"], 0),
        5: ([], encode_displacement(1) + encode_displacement(2 * size),  # a near pointer to SOURCE at FP+1
            deposit_memory_image(0x0F00, word(SOURCE).memory_image()) + ["d fp 0x0EFF"], 0),
        6: ([], encode_displacement(2 * size), base, SOURCE),
        7: ([], encode_displacement(at - (PROGRAM_ADDRESS + 1)), [], 0),
    }
    cases = []
    for mode, (operands, displacement, setup, index) in modes.items():
        for image in (value.memory_image(), [(number, TAG_WORD) for number in value.words]):
            stored = filler[:2 * size] + image + filler[3 * size:]
            cases.append(Case(f"LD type {type_code}, mode {mode}, memory {image}", [mode << 3 | type_code] + displacement,
                              [BELOW] + operands, [BELOW, value], areas={SOURCE: stored}, setup=setup, index=index))
    cases.append(Case("Load Zero of a slice", 0xD0 | type_code, [BELOW], trap=TRAP_ILLEGAL_INSTRUCTION))
    return cases


def load_cases():
    value = bcd_slice(0x123456, 3, 31)
    value.words[1] |= 0x8000  # the reserved bit is kept too
    cases = slice_load_cases(value, 6)
    for mode in range(1, 8):
        cases.append(Case(f"LD type 7, mode {mode}", [mode << 3 | 7, 0], [BELOW, word(0)],
                          trap=TRAP_ILLEGAL_INSTRUCTION))
    return cases


def check_built_slice(binary, report):
    """A program builds a slice with base digit 2 as plain words, loads it and uses it."""
    slice_words = bcd_slice(DESTINATION, 2, 5).words
    syllables = []
    for offset, value in enumerate(slice_words):
        syllables += word(value).push_syllables() + word(SOURCE + offset).push_syllables() + [0x03]  # ST by pointer
    syllables += word(SOURCE).push_syllables() + [0x1E]                                 # LD type 6 by pointer
    syllables += word(-123).push_syllables() + [OPCODE_CONVERT_DECIMAL, OPCODE_HALT]
    commands = (["reset"] + deposit_memory_image(DESTINATION, [(FILLER, FILLER_TAG)] * AREA_WORDS)
                + deposit_syllables(PROGRAM_ADDRESS, syllables)
                + [f"d pc 0x{PROGRAM_ADDRESS:X}", "step 11", "e sp",
                   f"e 0x{DESTINATION:X}-0x{DESTINATION + AREA_WORDS - 1:X}"])
    result = run_commands(binary, commands)
    image = result.words(DESTINATION, DESTINATION + AREA_WORDS - 1)
    expected = Operand(0, 5, 2).image_after(-123)
    report.check("a slice built in memory", image == expected and result.registers.get("sp") == 0xFFFE,
                 f"{describe_image(image)}, want {describe_image(expected)}: {result.text}")


def areas_at(source, destination, address):
    return {SOURCE: source.image(), address: destination.image()}


def main():
    binary = binary_from_arguments()
    report = Report("decimal")
    cases = (value_cases() + make_slice_cases() + type_error_cases() + invalid_number_cases() + memory_cases()
             + load_cases() + fill_cases() + get_cases() + put_cases() + take_cases() + drop_cases())
    for case, result in zip(cases, run_cases(binary, [case.commands for case in cases])):
        problems = case.problems(result)
        report.check(case.name, not problems, "; ".join(problems))
    check_built_slice(binary, report)
    check_drop_leaves_a_number(binary, report)
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
