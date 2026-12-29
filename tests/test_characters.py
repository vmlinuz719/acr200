"""
Tests for character slices: MKCS (60), LD type 5, CMP, ADD, MOVC (62), MOVCLA (63), MOVCLAP (64), MOVCRA (65),
MOVCRAP (66) and FILL (67) (and resuming them, with PSW.IP set), GETC (68), PUTC (69), TAKE (6A), DROP (6B), SCAN (6C),
SEEK (6D), and the instructions that handle a slice as a stack value or reject it. The moves, FILL, GETC, PUTC, TAKE and DROP of BCD slices are in test_decimal.py.
"""

import random
import tempfile

from acr200 import *
from test_decimal import AREA_WORDS, BELOW, FILLER, FILLER_TAG, Case, slice_load_cases

OPCODE_MAKE_SLICE = 0x60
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
SEARCHES = {"SCAN": 0x6C, "SEEK": 0x6D}
MOVES = {"MOVC": OPCODE_MOVE, "MOVCLA": OPCODE_MOVE_LEFT, "MOVCLAP": OPCODE_MOVE_PAD,
         "MOVCRA": OPCODE_MOVE_RIGHT, "MOVCRAP": OPCODE_MOVE_RIGHT_PAD, "ADD": 0x8A}  # ADD: MOVCLA, then advance
OPCODES = {**MOVES, "FILL": OPCODE_FILL}  # FILL is tested as a move of b"", without a source slice
PADDED = ("MOVCLAP", "MOVCRAP", "FILL")
RIGHT_ALIGNED = ("MOVCRA", "MOVCRAP")
PADDING = 0x2A
PADDING_WORD = Value(TAG_WORD, [0xAB00 | PADDING])  # the high byte is ignored
OPCODE_COMPARE = 0x8F
OPCODE_STORE_BY_POINTER = 0x03
TAG_CHARACTER_SLICE = 5
TRAP_PAGE_NOT_PRESENT = 2
TRAP_READ_ONLY = 4
TRAP_SLICE_BOUNDS = 13
AREA = 0x3000
OTHER_AREA = 0x4000
PSW_IN_PROGRESS = 0x0200
PSW_INTERRUPT_ENABLE = 0x0040
PSW_VIRTUAL_MEMORY = 0x0020
BCD_SLICE = Value(6, [0, 0])


def character_slice(address, length, base_character=0):
    return Value(TAG_CHARACTER_SLICE, [address & 0xFFFF, base_character << 9 | address >> 16, length])


def slice_after(name, destination, source_length):
    """The destination slice a move leaves: unchanged, but for ADD past what was copied, with no reserved bits."""
    if name != "ADD":
        return destination
    address = destination.words[0] | (destination.words[1] & 0xFF) << 16
    base, length = destination.words[1] >> 9 & 1, destination.words[2]
    copied = min(length, source_length)
    return character_slice((address + (base + copied) // 2) & 0xFFFFFF, length - copied, (base + copied) % 2)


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
    # Two-operand arithmetic, logic, CMP and shifts; CMP and ADD take two slices
    for opcode in [*range(0x8A, 0x91), *range(0x92, 0x98)]:
        pairs = [[value, value], [value, word(1)], [word(1), value], [value, Value(6, [0, 0])], [Value(6, [0, 0]), value]]
        for operands in pairs[1:] if opcode in (OPCODE_COMPARE, MOVES["ADD"]) else pairs:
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


def compare_case(destination, source, destination_base=0, source_base=0, addresses=(AREA, OTHER_AREA),
                 resume_at=None, stops_at=None, **options):
    """`resume_at` is the restart index of a CMP run with IP set, `stops_at` the one left by a page fault."""
    values = [character_slice(address, len(text), base) for address, text, base in
              zip(addresses, (destination, source), (destination_base, source_base))]
    for value in values:
        value.words[1] |= 0xFD00  # reserved bits are ignored
    areas = {addresses[0]: string_image(destination, destination_base),
             addresses[1]: string_image(source, source_base)}
    if stops_at is not None:
        options.update(after=[BELOW] + values + [word(stops_at)])
    elif "trap" not in options:
        first = resume_at or 0
        flags = (compare_flags(destination[first:], source[first:]) if first <= min(len(destination), len(source))
                 else compare_flags(len(destination), len(source)))
        options.update(after=[BELOW], flags=flags)
    operands = [BELOW] + values
    psw = options.pop("psw", PSW_SUPERVISOR | PSW_FLAGS)
    if resume_at is not None:
        operands.append(word(resume_at))
        psw |= PSW_IN_PROGRESS
    case = Case(f"CMP {destination[:20]}/{destination_base} {source[:20]}/{source_base} from {resume_at}",
                OPCODE_COMPARE, operands, areas=areas, psw=psw, **options)
    case.in_progress = stops_at is not None
    return case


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
        for resume_at in (None, 0, 1, 2, 3, 4, 5):
            cases.append(compare_case(b"abcdef", b"abcdef", addresses=addresses, trap=TRAP_PAGE_NOT_PRESENT,
                                      fault_address=0x3100, resume_at=resume_at, stops_at=max(resume_at or 0, 4),
                                      **paged))
        cases.append(compare_case(b"abcdef", b"abczzz", addresses=addresses, **paged))
        cases.append(compare_case(b"abcd", b"abcd", addresses=addresses, **paged))
    return cases


def resume_cases():
    """CMP with IP set: it starts at the index on the stack and does not look at earlier characters."""
    cases = []
    pairs = [(b"abcdefg", b"abcdefg"), (b"xbcdefg", b"abcdefg"), (b"abcdefg", b"abcxefg"), (b"abcd", b"zbcdefg"),
             (b"zbcdefg", b"abcd"), (b"", b"")]
    for first, second in pairs:
        for first_base in (0, 1):
            for second_base in (0, 1):
                for resume_at in (*range(9), 0xFFFF):  # an index past the end leaves the lengths to decide
                    cases.append(compare_case(first, second, first_base, second_base, resume_at=resume_at))

    # The top of the stack must be a word, with two character slices below it.
    one = character_slice(AREA, 1)
    for operands in ([one, one], [one, one, double_word(0)], [one, one, float32(0.0)], [one, one, BCD_SLICE],
                     [one, one, Value(9, [0])], [word(1), word(1)], [word(1), word(1), word(0)],
                     [one, word(1), word(0)], [word(1), one, word(0)], [BCD_SLICE, BCD_SLICE, word(0)],
                     [BCD_SLICE, BCD_SLICE], [one, BCD_SLICE, word(0)], [BCD_SLICE, one, word(0)]):
        for opcode in (OPCODE_COMPARE, *MOVES.values()):
            case = Case(f"{opcode:X} with IP set on {operands}", opcode, operands, trap=TRAP_TYPE_ERROR,
                        psw=PSW_SUPERVISOR | PSW_FLAGS | PSW_IN_PROGRESS)
            case.in_progress = True
            cases.append(case)

    for operands in ([one, one, word(0)], [one, one, double_word(0), word(0)], [one, one, BCD_SLICE, word(0)],
                     [BCD_SLICE, BCD_SLICE, word(0), word(0)], [one, BCD_SLICE, word(0), word(0)],
                     [one, one, word(0), double_word(0)]):
        for name in ("MOVCLAP", "MOVCRAP"):
            case = Case(f"{name} with IP set on {operands}", MOVES[name], operands, trap=TRAP_TYPE_ERROR,
                        psw=PSW_SUPERVISOR | PSW_FLAGS | PSW_IN_PROGRESS)
            case.in_progress = True
            cases.append(case)

    # The index does not fit on the stack: that fault is taken, and the instruction has not started.
    directory, table, present = 0x50, 0x51, 0x8000
    setup = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}"]
    setup += [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0xFF)]
    slices = [character_slice(AREA, 5), character_slice(OTHER_AREA, 5)]
    for name, opcode in {"CMP": OPCODE_COMPARE, **OPCODES}.items():
        operands = (slices[:1] if name == "FILL" else slices) + ([PADDING_WORD] if name in PADDED else [])
        cases.append(Case(f"{opcode:X} without room for the index", opcode,
                          [word(number) for number in range(0x100 - len(stack_image(operands)))] + operands,
                          trap=TRAP_PAGE_NOT_PRESENT, fault_address=0xFEFF, setup=setup,
                          psw=PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY))
    return cases


def moved_image(image, position, characters):
    """`image` after writing `characters`, a map from offsets to bytes, `position` bytes in."""
    data = bytearray(byte for value, _ in image for byte in (value >> 8, value & 0xFF))
    tags = [tag for _, tag in image]
    for offset, character in characters.items():
        data[position + offset] = character
        tags[(position + offset) // 2] = TAG_WORD
    return [(data[2 * index] << 8 | data[2 * index + 1], tag) for index, tag in enumerate(tags)]


def characters_written(name, source, destination_length, backward=False):
    """
    What a move writes, in order: (offset in the destination, character) pairs. A restart
    index counts these. Padding comes last, since it may overlap the source.
    """
    copied = min(len(source), destination_length)
    extra = destination_length - copied
    if name in RIGHT_ALIGNED:
        pairs = [(extra + index, source[len(source) - copied + index]) for index in range(copied)]
        padding = [(index, PADDING) for index in range(extra)]
    else:
        pairs = [(index, source[index]) for index in range(copied)]
        padding = [(copied + index, PADDING) for index in range(extra)]
    if backward:
        pairs.reverse()
    return pairs + (padding if name in PADDED else [])


def move_flags(name, destination_length, source_length, psw):
    """(N, Z, V, C) after a move that started with `psw`. MOVC and FILL do not change them."""
    negative, zero, overflow, carry = (psw >> bit & 1 for bit in (3, 2, 1, 0))
    if name not in ("MOVC", "FILL"):
        zero, overflow = int(source_length >= destination_length), int(source_length > destination_length)
    return negative, zero, overflow, carry


def move_case(name, destination, source, destination_base=0, source_base=0, addresses=(AREA, OTHER_AREA),
              resume_at=None, stops_at=None, **options):
    """The move `name` between two areas; `resume_at` and `stops_at` as in compare_case()."""
    values = [character_slice(address, len(text), base) for address, text, base in
              zip(addresses, (destination, source), (destination_base, source_base))]
    for value in values:
        value.words[1] |= 0xFD00
    areas = {addresses[0]: string_image(destination, destination_base),
             addresses[1]: string_image(source, source_base)}
    written = dict(characters_written(name, source, len(destination))[resume_at or 0:stops_at])
    if name == "FILL":
        values.pop()  # it has no source
    operands = [BELOW] + values + ([PADDING_WORD] if name in PADDED else [])
    if stops_at is not None:
        options.update(after=operands + [word(stops_at)])
    elif "trap" not in options:
        options.update(after=[BELOW, slice_after(name, values[0], len(source))])
    if stops_at is not None or "trap" not in options:
        options.update(areas_after={addresses[0]: moved_image(areas[addresses[0]],
                                                              destination_base, written)})
    # Without a given PSW, about half the cases start with the flags clear.
    default_flags = PSW_FLAGS if (len(destination) + destination_base + (resume_at or 0)) % 2 else 0
    psw = options.pop("psw", PSW_SUPERVISOR | default_flags)
    if "trap" not in options:
        options.update(flags=move_flags(name, len(destination), len(source), psw))
    in_progress = stops_at is not None
    if resume_at is not None:
        operands.append(word(resume_at))
        psw |= PSW_IN_PROGRESS
        in_progress = in_progress or "trap" in options
    case = Case(f"{name} {destination}/{destination_base} {source}/{source_base} from {resume_at}, {list(options)}",
                OPCODES[name], operands, areas=areas, psw=psw, **options)
    case.in_progress = in_progress
    return case


def overlapping_move_case(name, source_offset, destination_offset, length, resume_at=None, source_length=None):
    """The move `name` within one area; `length` is the destination's, and the source's unless that is given."""
    # The result is as if the source were read before anything is written.
    data = bytes(range(0x41, 0x41 + 2 * AREA_WORDS))
    image = [(data[index] << 8 | data[index + 1], FILLER_TAG) for index in range(0, len(data), 2)]
    source_length = length if source_length is None else source_length
    copied = min(length, source_length)
    distance = destination_offset - source_offset
    if name in RIGHT_ALIGNED:
        distance += length - source_length  # between the parts that are copied
    source = data[source_offset:source_offset + source_length]
    written = dict(characters_written(name, source, length, backward=0 < distance < copied)[resume_at or 0:])
    padding = [PADDING_WORD] if name in PADDED else []
    slices = [character_slice(AREA + destination_offset // 2, length, destination_offset % 2),
              character_slice(AREA + source_offset // 2, source_length, source_offset % 2)]
    return Case(f"{name} {source_length} to {length} characters, {source_offset} to {destination_offset} from {resume_at}",
                MOVES[name],
                [BELOW] + slices + padding + ([] if resume_at is None else [word(resume_at)]), [BELOW, slice_after(name, slices[0], source_length)],
                move_flags(name, length, source_length, PSW_FLAGS),
                areas={AREA: image}, areas_after={AREA: moved_image(image, destination_offset, written)},
                psw=PSW_SUPERVISOR | PSW_FLAGS | (0 if resume_at is None else PSW_IN_PROGRESS))


def move_cases(name):
    cases = []
    texts = [b"", b"a", b"ab", b"abc", b"\0\xFF\x80", b"abcdefgh"]
    for source in texts:
        for extra in (0, 1, 2, 5):  # destination characters past the source's length are kept
            for destination_base in (0, 1):
                for source_base in (0, 1):
                    destination = b"Z" * (len(source) + extra)
                    for resume_at in (None, 0, 1, 2, 7, 8, 0xFFFF):
                        cases.append(move_case(name, destination, source, destination_base, source_base, resume_at=resume_at))

    # Too long for the destination: the others copy what fits.
    if name != "MOVC":
        for source in texts[1:]:
            for length in range(len(source)):
                for destination_base in (0, 1):
                    for source_base in (0, 1):
                        for resume_at in (None, 0, 1, 2, 7, 8, 0xFFFF):
                            cases.append(move_case(name, b"Z" * length, source, destination_base, source_base,
                                                   resume_at=resume_at))
        for source_offset in range(6):
            for destination_offset in range(6):
                for resume_at in (None, 1, 3, 9):
                    cases.append(overlapping_move_case(name, source_offset, destination_offset, 4, resume_at, 8))
                    # The rest of the destination, which is padded or left alone, may overlap the source.
                    for source_length in (0, 1, 4):
                        cases.append(overlapping_move_case(name, source_offset, destination_offset, 9, resume_at,
                                                           source_length))

    # MOVC traps, and the fault address is that of the source slice.
    for destination, source in ((b"", b"a"), (b"ab", b"abc"), (b"a", b"abcdefgh")) if name == "MOVC" else ():
        for resume_at in (None, 0, 2):
            cases.append(move_case(name, destination, source, resume_at=resume_at, trap=TRAP_SLICE_BOUNDS,
                                   fault_address=STACK_END - 8))  # BELOW is 2 words, a slice 3

    for source_offset in range(6):
        for destination_offset in range(6):
            for length in (0, 1, 2, 3, 4, 5, 13):
                cases.append(overlapping_move_case(name, source_offset, destination_offset, length))
            for resume_at in (0, 1, 2, 4, 5, 9):
                cases.append(overlapping_move_case(name, source_offset, destination_offset, 5, resume_at))

    for addresses in ((0x1FFFE, OTHER_AREA), (AREA, 0x1FFFE)):  # across a 64K boundary
        cases.append(move_case(name, b"ABCDEFGH", b"abcdefg", 1, 1, addresses=addresses))

    one, other = character_slice(AREA, 1), character_slice(OTHER_AREA, 1)
    for wrong in (word(1), double_word(1), float32(1.0), float64(1.0), BCD_SLICE, Value(9, [0])):
        for operands in ([one, wrong], [wrong, other], [wrong, wrong]):
            if operands != [BCD_SLICE, BCD_SLICE] and not (name == "ADD" and operands == [wrong, wrong]):
                operands += [PADDING_WORD] if name in PADDED else []
                cases.append(Case(f"{name} on {operands}", MOVES[name], operands, trap=TRAP_TYPE_ERROR))
        if name in PADDED and wrong.tag != TAG_WORD:
            cases.append(Case(f"{name} with padding {wrong}", MOVES[name], [one, other, wrong], trap=TRAP_TYPE_ERROR))

    # Stopped by a missing or read-only page after 4 characters; what was copied stays.
    directory, table, present, read_only = 0x50, 0x51, 0x8000, 0x2000
    setup = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}"]
    setup += [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0x30, 0x40, 0xFF)]
    paged = {"psw": PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY}
    edge = 0x30FE
    locked = setup + [f"d 0x{(table << 8) + 0x31:X} 0x{present | read_only | 0x31:X}"]
    for addresses, commands, trap in (((edge, OTHER_AREA), setup, TRAP_PAGE_NOT_PRESENT),
                                      ((OTHER_AREA, edge), setup, TRAP_PAGE_NOT_PRESENT),
                                      ((edge, OTHER_AREA), locked, TRAP_READ_ONLY)):
        # The right-aligned moves do not copy to the first of the 7 characters.
        reached = 3 if name in RIGHT_ALIGNED and addresses[0] == edge else 4
        for resume_at in (None, 0, 1, 3, 4, 5):
            stops_at = max(resume_at or 0, reached)
            cases.append(move_case(name, b"ABCDEFG", b"abcdef", addresses=addresses, trap=trap,
                                   fault_address=edge + (stops_at + 4 - reached) // 2,
                                   resume_at=resume_at, stops_at=stops_at, setup=commands, **paged))
        if name == "MOVCLAP" and addresses[0] == edge:  # stopped while padding, not copying
            for resume_at in (None, 0, 2, 3, 4, 5):
                cases.append(move_case(name, b"ABCDEFG", b"ab", addresses=addresses, trap=trap, fault_address=0x3100,
                                       resume_at=resume_at, stops_at=max(resume_at or 0, 4), setup=commands, **paged))
        if name in ("MOVCLA", "MOVCLAP", "ADD"):  # the part that does not fit is not read
            cases.append(move_case(name, b"ABCD", b"abcdef", addresses=addresses, setup=commands, **paged))
        cases.append(move_case(name, b"ABCD", b"abcd", addresses=addresses, setup=commands, **paged))
    before_edge = 0x2FFF  # page 2F is missing
    if name in RIGHT_ALIGNED:  # the part that does not fit is not read
        cases.append(move_case(name, b"ABCD", b"abcdef", addresses=(OTHER_AREA, before_edge), setup=setup, **paged))
    if name == "MOVCRAP":  # stopped while padding the 5 characters before the 2 copied; the third one is present
        for resume_at in (None, 0, 1, 2, 3):
            cases.append(move_case(name, b"ABCDEFG", b"ab", addresses=(before_edge, OTHER_AREA), trap=TRAP_PAGE_NOT_PRESENT,
                                   fault_address=before_edge, resume_at=resume_at, stops_at=max(resume_at or 0, 2),
                                   setup=setup, **paged))
        for resume_at in (4, 6, 7):
            cases.append(move_case(name, b"ABCDEFG", b"ab", addresses=(before_edge, OTHER_AREA), resume_at=resume_at,
                                   setup=setup, **paged))
    if name == "MOVCRA":  # the part left alone is not touched
        cases.append(move_case(name, b"ABCDEF", b"abcd", addresses=(before_edge, OTHER_AREA), setup=setup, **paged))
    cases.append(move_case(name, b"ABCDEFG", b"abcdef", addresses=(OTHER_AREA, edge), setup=locked, **paged))
    return cases


def fill_cases():
    cases = []
    for length in (0, 1, 2, 3, 4, 7, 16):
        for destination_base in (0, 1):
            for resume_at in (None, 0, 1, 2, 7, 16, 0xFFFF):
                for psw in (PSW_SUPERVISOR, PSW_SUPERVISOR | PSW_FLAGS):
                    cases.append(move_case("FILL", b"Z" * length, b"", destination_base, resume_at=resume_at, psw=psw))
    cases.append(move_case("FILL", b"ABCDEFGH", b"", 1, addresses=(0x1FFFE, OTHER_AREA)))  # across a 64K boundary

    one = character_slice(AREA, 1)
    in_progress = PSW_SUPERVISOR | PSW_FLAGS | PSW_IN_PROGRESS
    for wrong in (double_word(1), float32(1.0), float64(1.0), BCD_SLICE, one, Value(9, [0])):
        cases.append(Case(f"FILL with {wrong}", OPCODE_FILL, [one, wrong], trap=TRAP_TYPE_ERROR))
        for operands in ([one, PADDING_WORD, wrong], [one, wrong, word(0)]):
            cases.append(Case(f"FILL resumed on {operands}", OPCODE_FILL, operands, trap=TRAP_TYPE_ERROR, psw=in_progress))
            cases[-1].in_progress = True
    for wrong in (word(1), double_word(1), float32(1.0), Value(9, [0])):
        cases.append(Case(f"FILL of {wrong}", OPCODE_FILL, [wrong, PADDING_WORD], trap=TRAP_TYPE_ERROR))
    # Filling a BCD number is never interrupted, so it cannot be resumed.
    for wrong in (word(1), BCD_SLICE):
        cases.append(Case(f"FILL of {wrong} resumed", OPCODE_FILL, [wrong, PADDING_WORD, word(0)], trap=TRAP_TYPE_ERROR,
                          psw=in_progress))
        cases[-1].in_progress = True

    # Stopped by a missing or read-only page after 4 characters; what was filled stays.
    directory, table, present, read_only = 0x50, 0x51, 0x8000, 0x2000
    setup = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}"]
    setup += [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0x30, 0xFF)]
    locked = setup + [f"d 0x{(table << 8) + 0x31:X} 0x{present | read_only | 0x31:X}"]
    options = {"addresses": (0x30FE, OTHER_AREA), "psw": PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY}
    for commands, trap in ((setup, TRAP_PAGE_NOT_PRESENT), (locked, TRAP_READ_ONLY)):
        for resume_at in (None, 0, 1, 3, 4, 5):
            cases.append(move_case("FILL", b"ABCDEFG", b"", trap=trap, fault_address=0x3100, resume_at=resume_at,
                                   stops_at=max(resume_at or 0, 4), setup=commands, **options))
        cases.append(move_case("FILL", b"ABCD", b"", setup=commands, **options))
    return cases


def get_cases():
    """GETC: the first character is pushed, and the slice starts at the next one. Z means it was the last."""
    cases = []
    text = b"\0a\xFF\x80z"
    for address in (AREA, 0x1FFFF):  # the second: the address may carry into the selector
        for base in (0, 1):
            areas = {address: string_image(text, base)}
            for first in range(len(text)):
                for length in (len(text) - first, 1, 0xFFFF):
                    position = base + first
                    before = character_slice(address + position // 2, length, position % 2)
                    before.words[1] |= 0xFD00  # reserved bits are ignored, and cleared
                    after = character_slice(address + (position + 1) // 2, length - 1, (position + 1) % 2)
                    for others in (0, 1):  # N, V and C are not changed
                        cases.append(Case(f"GETC at {before}", OPCODE_GET, [BELOW, before],
                                          [BELOW, after, word(text[first])], (others, int(length == 1), others, others),
                                          areas=areas, psw=PSW_SUPERVISOR | (PSW_FLAGS if others else 0)))
            cases.append(Case(f"GETC of nothing at {address:X}/{base}", OPCODE_GET,
                              [BELOW, character_slice(address, 0, base)], areas=areas, trap=TRAP_SLICE_BOUNDS,
                              fault_address=STACK_END - 5))
    for wrong in (word(1), double_word(1), float32(1.0), float64(1.0), Value(7, [0, 0, 0]), Value(8, [0] * 6),
                  Value(9, [0])):
        cases.append(Case(f"GETC of {wrong}", OPCODE_GET, [character_slice(AREA, 1), wrong], trap=TRAP_TYPE_ERROR))

    # GETC is not a long instruction: it neither uses nor changes IP.
    cases.append(Case("GETC with IP set", OPCODE_GET, [character_slice(AREA, 2)], [character_slice(AREA, 1, 1), word(0x61)],
                      (1, 0, 1, 1), areas={AREA: string_image(b"ab", 0)}, psw=PSW_SUPERVISOR | PSW_FLAGS | PSW_IN_PROGRESS))
    cases[-1].in_progress = True

    # Virtual page FFFF is mapped to physical page 30, so a slice can run around the end of the address space.
    directory, table, last_table, present = 0x50, 0x51, 0x52, 0x8000
    setup = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d 0x{(directory << 8) + 0xFF:X} 0x{present | last_table:X}",
             f"d 0x{(last_table << 8) + 0xFF:X} 0x{present | 0x30:X}", f"d pdr 0x{directory:X}"]
    setup += [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0x30, 0xFF)]
    virtual = {"psw": PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY, "setup": setup}
    end = {0x30FF: string_image(b"ab", 0)}
    for before, after, character in ((character_slice(0xFFFFFF, 3, 1), character_slice(0, 2), 0x62),
                                     (Value(6, [0xFFFF, 0x0FFF]), Value(6, [0, 0x0800]), 2)):
        cases.append(Case(f"GETC at the last address {before}", OPCODE_GET, [before], [after, word(character)],
                          (1, 0, 1, 1), areas=end,
                          **virtual))
    # Only the word with the character has to be present.
    cases.append(Case("GETC before a missing page", OPCODE_GET, [character_slice(0x30FF, 9, 1)],
                      [character_slice(0x3100, 8), word(0x62)], (1, 0, 1, 1), areas=end, **virtual))
    cases.append(Case("GETC in a missing page", OPCODE_GET, [character_slice(0x3100, 8)], trap=TRAP_PAGE_NOT_PRESENT,
                      fault_address=0x3100, **virtual))
    # No room for the character on the stack: the slice is not changed.
    for value in (character_slice(0x30FF, 2), Value(6, [0x30FF, 1 << 10 | 1 << 8])):
        below = [word(number) for number in range(0x100 - len(value.words))]
        cases.append(Case(f"GETC of {value} at the start of a page", OPCODE_GET, below + [value], areas=end,
                          trap=TRAP_PAGE_NOT_PRESENT, fault_address=0xFEFF, **virtual))
    return cases


def put_cases():
    """PUTC: the first character is replaced, nothing else, and the slice starts at the next one."""
    cases = []
    for address in (AREA, 0x1FFFF):
        for base in (0, 1):
            image = string_image(b"ABCDE", base)
            for position in range(5):
                for length in (1, 2, 0xFFFF):
                    for others, value in ((0, 0x61), (1, 0xFF80), (1, 0x100)):  # the high byte is ignored
                        start = base + position
                        before = character_slice(address + start // 2, length, start % 2)
                        before.words[1] |= 0xFD00
                        after = character_slice(address + (start + 1) // 2, length - 1, (start + 1) % 2)
                        cases.append(Case(f"PUTC of {value:X} at {before}", OPCODE_PUT, [BELOW, before, word(value)],
                                          [BELOW, after], (others, int(length == 1), others, others),
                                          areas={address: image},
                                          areas_after={address: moved_image(image, start, {0: value & 0xFF})},
                                          psw=PSW_SUPERVISOR | (PSW_FLAGS if others else 0)))
            cases.append(Case(f"PUTC to nothing at {address:X}/{base}", OPCODE_PUT,
                              [BELOW, character_slice(address, 0, base), word(0x61)], areas={address: image},
                              trap=TRAP_SLICE_BOUNDS, fault_address=STACK_END - 5))
    one = character_slice(AREA, 1)
    for wrong in (double_word(1), float32(1.0), float64(1.0), one, BCD_SLICE, Value(7, [0, 0, 0]), Value(9, [0])):
        cases.append(Case(f"PUTC of {wrong}", OPCODE_PUT, [one, wrong], trap=TRAP_TYPE_ERROR))
    for wrong in (word(1), double_word(1), float32(1.0), Value(7, [0, 0, 0]), Value(9, [0])):
        cases.append(Case(f"PUTC to {wrong}", OPCODE_PUT, [wrong, word(1)], trap=TRAP_TYPE_ERROR))

    # Missing and read-only pages: nothing changes. A stack page is read-only in the last cases.
    directory, table, present, read_only = 0x50, 0x51, 0x8000, 0x2000
    setup = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}"]
    setup += [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0x30)]
    stack = [f"d 0x{(table << 8) + 0xFF:X} 0x{present | 0xFF:X}"]
    locked_stack = [f"d 0x{(table << 8) + 0xFF:X} 0x{present | read_only | 0xFF:X}"]
    locked = [f"d 0x{(table << 8) + 0x31:X} 0x{present | read_only | 0x31:X}"]
    psw = PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY
    area = {0x30FE: string_image(b"abcdef", 0)}
    for kind in ("string", "BCD"):
        def slice_at(address, digits=2):
            return character_slice(address, digits) if kind == "string" else Value(6, [address, digits << 10])
        for commands, trap, address, fault in ((stack, TRAP_PAGE_NOT_PRESENT, 0x3100, 0x3100),
                                               (stack + locked, TRAP_READ_ONLY, 0x3100, 0x3100),
                                               (locked_stack, TRAP_READ_ONLY, 0x30FE, None)):
            value = slice_at(address)
            cases.append(Case(f"PUTC to a {kind}, trap {trap} at {address:X}", OPCODE_PUT, [value, word(5)], areas=area,
                              trap=trap, fault_address=fault or STACK_END - len(value.words), setup=setup + commands,
                              psw=psw))
    return cases


def take_cases():
    """TAKE: only the length of the slice changes. Memory is not accessed: the address is missing."""
    cases = []
    for length in (0, 1, 5, 0x8000, 0xFFFF):
        for new_length in (0, 1, 4, 5, 6, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x80000000, 0xFFFFFFFF):
            for count in [word(new_length)] * (new_length <= 0xFFFF) + [double_word(new_length)]:
                before = character_slice(0xABCDEF, length, 1)
                before.words[1] |= 0xFD00  # reserved bits are ignored, and cleared
                if new_length > length:
                    cases.append(Case(f"TAKE {count} of {length}", OPCODE_TAKE, [BELOW, before, count],
                                      trap=TRAP_SLICE_BOUNDS, fault_address=STACK_END - 5 - len(count.words)))
                    continue
                for psw in (PSW_SUPERVISOR, PSW_SUPERVISOR | PSW_FLAGS):
                    cases.append(Case(f"TAKE {count} of {length}", OPCODE_TAKE, [BELOW, before, count],
                                      [BELOW, character_slice(0xABCDEF, new_length, 1)], psw=psw))
    one = character_slice(AREA, 1)
    for wrong in (float32(1.0), float64(1.0), one, BCD_SLICE, Value(7, [0, 0, 0]), Value(9, [0])):
        cases.append(Case(f"TAKE with length {wrong}", OPCODE_TAKE, [one, wrong], trap=TRAP_TYPE_ERROR))
    for wrong in (word(1), double_word(1), float32(1.0), Value(7, [0, 0, 0]), Value(9, [0])):
        for count in (word(1), double_word(1)):
            cases.append(Case(f"TAKE {count} of {wrong}", OPCODE_TAKE, [wrong, count], trap=TRAP_TYPE_ERROR))
    return cases


def drop_cases():
    """DROP: the slice starts that many characters later. Memory is not accessed, and the address wraps."""
    cases = []
    for address in (0xABCDEF, 0x1FFFF, 0xFFFFFF):
        for base in (0, 1):
            for length in (0, 1, 5, 0x8000, 0xFFFF):
                for number in (0, 1, 2, 5, 6, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x80000000, 0xFFFFFFFF):
                    for count in [word(number)] * (number <= 0xFFFF) + [double_word(number)]:
                        before = character_slice(address, length, base)
                        before.words[1] |= 0xFD00
                        if number > length:
                            cases.append(Case(f"DROP {count} of {length}", OPCODE_DROP, [BELOW, before, count],
                                              trap=TRAP_SLICE_BOUNDS, fault_address=STACK_END - 5 - len(count.words)))
                            continue
                        after = character_slice((address + (base + number) // 2) & 0xFFFFFF, length - number,
                                                (base + number) % 2)
                        for psw in (PSW_SUPERVISOR, PSW_SUPERVISOR | PSW_FLAGS):
                            cases.append(Case(f"DROP {count} of {length} at {address:X}/{base}", OPCODE_DROP,
                                              [BELOW, before, count], [BELOW, after], psw=psw))
    one = character_slice(AREA, 1)
    for operands in ([one, float32(1.0)], [one, one], [one, BCD_SLICE], [one, Value(9, [0])], [word(1), word(1)],
                     [double_word(1), double_word(1)], [float32(1.0), word(1)], [Value(7, [0, 0, 0]), word(1)]):
        cases.append(Case(f"DROP on {operands}", OPCODE_DROP, operands, trap=TRAP_TYPE_ERROR))
    return cases


def wanted_bytes(value):
    return b"".join(number.to_bytes(2, "big") for number in value.words)


def scan_case(name, text, wanted, base=0, address=AREA, resume_at=None, stops_at=None, psw=PSW_SUPERVISOR | PSW_FLAGS, **options):
    """`resume_at` is the restart index of a SCAN run with IP set, `stops_at` the one left by a page fault."""
    value = character_slice(address, len(text), base)
    value.words[1] |= 0xFD00  # reserved bits are ignored, and cleared
    operands = [BELOW, value, wanted]
    if stops_at is not None:
        options.update(after=operands + [word(stops_at)])
    else:
        index = next((index for index in range(resume_at or 0, len(text))
                      if (text[index] in wanted_bytes(wanted)) == (name == "SCAN")), len(text))
        after = character_slice((address + (base + index) // 2) & 0xFFFFFF, len(text) - index, (base + index) % 2)
        others = int(psw & PSW_FLAGS != 0)
        options.update(after=[BELOW, after], flags=(others, int(index == len(text)), others, others))
    if resume_at is not None:
        operands = operands + [word(resume_at)]
        psw |= PSW_IN_PROGRESS
    case = Case(f"{name} {text[:20]}/{base} for {wanted} from {resume_at}", SEARCHES[name], operands,
                areas={address: string_image(text, base)}, psw=psw, **options)
    case.in_progress = stops_at is not None
    return case


def scan_cases(name):
    """SCAN, or SEEK, which looks for a character that is not one of those given."""
    opcode, seek = SEARCHES[name], name == "SEEK"
    cases = []
    searches = [word(0x6161), word(0x6162), word(0x6261), word(0x0061), word(0x7A7A), word(0xEEEE), word(0xFF80),
                double_word(0x61626364), double_word(0x7A7A7A67), double_word(0x677A7A7A), double_word(0x7A677A7A),
                double_word(0x7A7A677A), double_word(0)]
    texts = [b"", b"a", b"b", b"abcdefg", b"gfedcba", b"xyxyxya", b"xxxxxxx", b"xx\0a", b"x\x80\xFF", b"aaaa", b"aabaabz", b"zzzzzzz"]
    for text in texts:
        for wanted in searches:
            for base in (0, 1):
                for psw in (PSW_SUPERVISOR, PSW_SUPERVISOR | PSW_FLAGS):
                    cases.append(scan_case(name, text, wanted, base, psw=psw))
    for text in (b"abcdefg", b"axxaxxa", b""):
        for base in (0, 1):
            for resume_at in (*range(9), 0xFFFF):  # earlier characters are not looked at
                for wanted in (word(0x6161), double_word(0x7A7A7A67)):
                    cases.append(scan_case(name, text, wanted, base, resume_at=resume_at))

    # Addresses that carry into the selector, and the longest length: memory is 0 apart from what a case deposits.
    for base in (0, 1):
        cases.append(scan_case(name, b"aaaaafg" if seek else b"abcdefg", word(0x6161 if seek else 0x6667), base,
                               address=0x1FFFE))
    long_slice = character_slice(0x20000, 0xFFFF, 1)  # its last character is the low byte of 27FFF
    for value, after, flags in ((0x0061, character_slice(0x27FFF, 1, 1), (1, 0, 1, 1)),
                                (0x0000, character_slice(0x28000, 0), (1, 1, 1, 1))):
        cases.append(Case(f"{name} 65535 characters, last word {value:04X}", opcode,
                          [BELOW, long_slice, word(0 if seek else 0x6161)], [BELOW, after], flags,
                          setup=[f"d 0x27FFF 0x{value:04X}", "d 0x28000 0x6161"]))

    # Type errors, with and without IP set.
    one = character_slice(AREA, 1)
    for operands in ([one, float32(1.0)], [one, one], [one, BCD_SLICE], [one, Value(9, [0])], [word(1), word(1)],
                     [BCD_SLICE, word(1)], [BCD_SLICE, double_word(1)], [Value(7, [0, 0, 0]), word(1)]):
        cases.append(Case(f"{name} on {operands}", opcode, operands, trap=TRAP_TYPE_ERROR))
    for operands in ([one, word(1)], [one, word(1), double_word(0)], [one, word(1), one], [one, one, word(0)],
                     [word(1), word(1), word(0)], [BCD_SLICE, word(1), word(0)], [one, float32(1.0), word(0)]):
        cases.append(Case(f"{name} with IP set on {operands}", opcode, operands, trap=TRAP_TYPE_ERROR,
                          psw=PSW_SUPERVISOR | PSW_FLAGS | PSW_IN_PROGRESS))
        cases[-1].in_progress = True

    # A string that runs into a missing page faults only if SCAN gets that far.
    directory, table, present, read_only = 0x50, 0x51, 0x8000, 0x2000
    root = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}"]
    psw = PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY
    paged = {"setup": root + [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0x30, 0xFF)],
             "psw": psw, "address": 0x30FE}
    passed_over = word(0x7A7A) if seek else word(0x6666)  # none of the first five characters stops the search
    text = b"zzzzzf" if seek else b"abcdef"
    for wanted in (passed_over, double_word(0x7A7A7A7A if seek else 0x7A7A7A66)):
        for resume_at in (None, 0, 1, 3, 4, 5):
            cases.append(scan_case(name, text, wanted, resume_at=resume_at, stops_at=max(resume_at or 0, 4),
                                   trap=TRAP_PAGE_NOT_PRESENT, fault_address=0x3100, **paged))
    cases.append(scan_case(name, b"zzzdzz" if seek else b"abcdef", word(0x7A7A if seek else 0x6664), **paged))
    cases.append(scan_case(name, text[:4], passed_over, **paged))

    # The slice cannot be stored: the index is that of the match, or the length. Then: no room for the index.
    setup = root + [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0x30, 0xFE)]
    setup.append(f"d 0x{(table << 8) + 0xFF:X} 0x{present | read_only | 0xFF:X}")
    # Both look for the d in the text: SEEK by passing over the rest.
    text = b"zzzdzz" if seek else b"abcdef"
    for wanted in (word(0x7A7A), word(0x647A), word(0x6464), double_word(0x7A7A7A64)):
        for resume_at in (None, 0, 2, 3, 6, 9):
            operands = [word(number) for number in range(0x100 - 3)] + [character_slice(AREA, 6), wanted]
            start = resume_at or 0
            index = next((at for at in range(start, 6) if (text[at] in wanted_bytes(wanted)) != seek), 6)
            cases.append(Case(f"{name} for {wanted} with a read-only slice from {resume_at}", opcode,
                              operands + ([] if resume_at is None else [word(resume_at)]), operands + [word(index)],
                              trap=TRAP_READ_ONLY, fault_address=0xFF00, areas={AREA: string_image(text, 0)},
                              setup=setup, psw=psw | (0 if resume_at is None else PSW_IN_PROGRESS)))
            cases[-1].in_progress = True
        operands = [character_slice(0x4000, 5), wanted]
        cases.append(Case(f"{name} for {wanted} without room for the index", opcode,
                          [word(number) for number in range(0x100 - len(stack_image(operands)))] + operands,
                          trap=TRAP_PAGE_NOT_PRESENT, fault_address=0xFEFF, setup=paged["setup"], psw=psw))
    return cases


def check_interrupted_scan(binary, report, device, name):
    """Look for the last of 65535 characters, 0 but for that one. It must be found (Z clear) and be the last (GETC sets Z)."""
    opcode, wanted = SEARCHES[name], double_word(0x55AABBCC if name == "SCAN" else 0x00AABBCC)
    work = 0x30000
    nested = push(word(0x340), word(200)) + [OPCODE_MAKE_SLICE] + push(word(0x5555)) + [opcode, 0x81]  # DLT
    finish = push(word(1), word(WRONG_ADDRESS)) + [OPCODE_STORE_BY_POINTER, OPCODE_HALT]
    one_round = load_slice(0) + push(wanted) + [opcode, 0x53, len(finish)] + finish  # BNEQ
    one_round += [OPCODE_GET, 0x52, len(finish)] + finish + [0x81, 0x81]                                   # BEQL
    commands = interrupted_program_commands(device, [character_slice(work, 0xFFFF)], one_round, nested)
    commands.insert(1, f"d 0x{work + 0x7FFF:X} 0x5500")
    result = run_commands(binary, commands)
    report.check(f"{name} interrupted by the {device}", interrupts_were_seen(result), result.text[-600:])


def append_cases():
    """ADD when the new destination slice cannot be stored: all is copied, and the index says so."""
    directory, table, present, read_only = 0x50, 0x51, 0x8000, 0x2000
    setup = [f"d 0x{directory << 8:X} 0x{present | table:X}", f"d pdr 0x{directory:X}"]
    setup += [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in (0x01, 0x30, 0x40, 0xFE)]
    setup.append(f"d 0x{(table << 8) + 0xFF:X} 0x{present | read_only | 0xFF:X}")
    cases = []
    for source in (b"", b"abc", b"abcdefgh"):
        for resume_at in (None, 0, 1, 5):
            copied = min(len(source), 5)
            areas = {AREA: string_image(b"ZZZZZ", 1), OTHER_AREA: string_image(source, 0)}
            written = {index: source[index] for index in range(resume_at or 0, copied)}
            # The destination slice starts the read-only page FF; the source slice and the index are in page FE.
            operands = [word(number) for number in range(0x100 - 3)]
            operands += [character_slice(AREA, 5, 1), character_slice(OTHER_AREA, len(source))]
            cases.append(Case(f"ADD of {source} to a read-only slice from {resume_at}", MOVES["ADD"],
                              operands + ([] if resume_at is None else [word(resume_at)]), operands + [word(copied)],
                              trap=TRAP_READ_ONLY, fault_address=0xFF00, areas=areas,
                              areas_after={AREA: moved_image(areas[AREA], 1, written)}, setup=setup,
                              psw=PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY
                              | (0 if resume_at is None else PSW_IN_PROGRESS)))
            cases[-1].in_progress = True
    return cases


def check_appending(binary, report):
    """Strings added one after another, until they do not fit."""
    buffer, strings = 0x3000, [b"Hello", b"", b", ", b"world", b"!!!!"]
    program = push(word(buffer), word(14)) + [OPCODE_MAKE_SLICE]
    commands = ["reset"]
    for index, text in enumerate(strings):
        commands += deposit_syllables(OTHER_AREA + 16 * index, text)
        program += push(word(OTHER_AREA + 16 * index), word(len(text))) + [OPCODE_MAKE_SLICE, MOVES["ADD"]]
    result = run_commands(binary, commands + deposit_syllables(PROGRAM_ADDRESS, program + [OPCODE_HALT])
                          + [f"go 0x{PROGRAM_ADDRESS:X}", "e sp psw", f"e 0x{buffer:X}-0x{buffer + 7:X}", "e 0xFFFD-0xFFFF"])
    got = b"".join(value.to_bytes(2, "big") for value, _ in result.words(buffer, buffer + 7))
    report.check("adding strings", got == b"Hello, world!!\0\0" and result.flags() == (0, 1, 1, 0)
                 and result.words(0xFFFD, 0xFFFF) == character_slice(buffer + 7, 0).memory_image()
                 and result.registers["sp"] == 0xFFFD and result.trap is None, result.text[-500:])


def check_move_after_page_faults(binary, report, name):
    """
    The move `name`, or FILL, over missing pages, with a handler that maps them; it moves a
    string itself first.
    """
    gate_table, directory, table, present = 0x50, 0x60, 0x61, 0x8000
    gate = (gate_table << 8) + 2 * (2048 + TRAP_PAGE_NOT_PRESENT)
    handler, fault_count = 0x200, 0x280
    count = push(word(fault_count))
    handler_code = (push(word(0x2F0), word(9)) + [OPCODE_MAKE_SLICE] + push(word(0x2E0), word(9)) + [OPCODE_MAKE_SLICE]
                    + [OPCODE_MOVE, 0x81, 0x21, 6] + push(word(-8)) + [0x95, 0xC8]  # LDL FP+6; LDCW -8; LSHL; CVTW: the page
                    + [0x80] + push(word(present)) + [0x8D]                       # CPY; LDCW; OR: its page table entry
                    + [0x89] + push(word(table << 8)) + [0x8A, 0x03]              # SWP; LDCW; ADD; ST by pointer
                    + count + [0x18, 0x82] + count + [0x03, 0x40])                # add 1 to the count; RET
    text = random.Random(63).randbytes(600)
    source = 0x30FE  # 600 characters from here end in the third page
    for title, destination, faults in (("apart", 0x40FE, 4), ("up over itself", source + 10, 2),
                                       ("down over itself", source - 10, 2)):
        # MOVCLA: 7 source characters do not fit. MOVCLAP: the last 50 characters are padding.
        # MOVCRA: the 8 source characters before the text do not fit. MOVCRAP: the first 50 are padding.
        source_length = len(text) + {"MOVC": 0, "MOVCLA": 7, "MOVCLAP": -50, "MOVCRA": 8, "MOVCRAP": -50, "ADD": 7,
                                     "FILL": -len(text)}[name]
        expected = text[:source_length]
        expected = (expected.rjust if name in RIGHT_ALIGNED else expected.ljust)(len(text), bytes([PADDING]))
        slices = [character_slice(destination, len(text)),
                  character_slice(source - (4 if name == "MOVCRA" else 0), source_length)]
        if name == "FILL":  # only the two missing pages of the destination
            slices, faults = slices[:1], 2
        stack = stack_image([BELOW] + slices + ([PADDING_WORD] if name in PADDED else []))
        start, final = STACK_END - len(stack), STACK_END - 5
        commands = (["reset"] + deposit_memory_image(start, stack)
                    + deposit_syllables(PROGRAM_ADDRESS, [OPCODES[name], OPCODE_HALT])
                    + deposit_syllables(handler, handler_code) + [f"d 0x{fault_count:X} 0"]
                    + deposit_syllables(source, text)
                    + [f"d 0x{gate:X} 0x{handler:X}", f"d 0x{gate + 1:X} 0x0200",
                       f"d 0x{directory << 8:X} 0x{present | table:X}"]
                    + [f"d 0x{(table << 8) + page:X} 0x{present | page:X}"
                       for page in (0x01, 0x02, 0x0F, gate >> 8, table, 0x30, 0x40, 0xFF)]
                    + [f"d cgtr 0x{gate_table:X}", f"d pdr 0x{directory:X}", "d isp 0x1000", f"d sp 0x{start:X}",
                       f"d psw 0x{PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY:X}", f"d pc 0x{PROGRAM_ADDRESS:X}",
                       "step 200", "e sp psw", "d psw 0x80", f"e 0x{fault_count:X}", f"e 0x{final:X}-0xFFFF",
                       f"e 0x{destination:X}-0x{destination + len(text) // 2 - 1:X}"])
        result = run_commands(binary, commands)
        got = (result.trap, result.stopped_at, result.registers["sp"], result.flags(),
               result.words(fault_count, fault_count)[0][0], result.words(final, STACK_END - 1))
        want = (None, code_location(PROGRAM_ADDRESS + 1, 0), final,
                move_flags(name, len(text), source_length, PSW_FLAGS), faults,
                stack_image([BELOW, slice_after(name, slices[0], source_length)]))
        moved = [value for value, _ in result.words(destination, destination + len(text) // 2 - 1)]
        report.check(f"{name} retried after page faults, {title}", got == want
                     and moved == syllables_to_words(expected),
                     f"{got}, want {want}: {result.text[:300]}")


def push(*values):
    return [syllable for value in values for syllable in value.push_syllables()]


COUNT_ADDRESS, WRONG_ADDRESS, INDEX_ADDRESS, SLICES_ADDRESS = 0x280, 0x281, 0x282, 0x290


def interrupted_program_commands(device, slices, one_round, nested):
    """
    Console commands for a program that runs the syllables `one_round` under interrupts
    from the clock, or from the disk, which each round starts on a transfer.
    The handler counts the interrupts whose record has IP set, keeps the restart index it finds
    on the program's stack, and runs `nested` itself. The program stops after a round when the
    count is five or more, or after 1000 rounds. `slices` are put in memory at SLICES_ADDRESS.
    """
    clock_control, clock_reload, disk_control = 0xFF010, 0xFF011, 0xFF020
    if device == "clock":
        vector = 0x44
        start_device = [f"d 0x{clock_reload:X} 10000", f"d 0x{clock_control:X} 0xC000"]
        acknowledge = push(word(0xE000), double_word(clock_control)) + [OPCODE_STORE_BY_POINTER]  # clear TICK
    else:
        vector = 0x48
        # One block to 60000; no image is attached, but the disk still interrupts, with ERROR set.
        start_device = [f"d 0x{disk_control + 4:X} 6", f"d 0x{disk_control + 5:X} 256"]
        acknowledge = []
        one_round = push(word(0x1001), double_word(disk_control)) + [OPCODE_STORE_BY_POINTER] + one_round
    gate_table, handler, program = 0x5000, 0x200, PROGRAM_ADDRESS
    gate = gate_table + 2 * (2048 + vector)
    count = push(word(COUNT_ADDRESS))
    add_one = count + [0x18, 0x82] + count + [OPCODE_STORE_BY_POINTER]
    add_one += [0x21, 3, 0x18] + push(word(INDEX_ADDRESS)) + [OPCODE_STORE_BY_POINTER]  # LDL FP+3 (old SP); LDW (TOS); ST
    handler_code = (acknowledge + nested
                    + [0x20, 5] + push(word(PSW_IN_PROGRESS)) + [0x8C, 0x86, 0x52, len(add_one)]  # LDW FP+5; AND; TST; BEQL
                    + add_one + [0x40])                                                           # RET
    # One round; BLSS over HLT unless the count is 5; SOBGTR FP, back to the start
    body = one_round + count + [0x18] + push(word(5)) + [OPCODE_COMPARE, 0x54, 1, OPCODE_HALT]
    body += [0x5E, 0] + encode_displacement(-(len(body) + 3))
    slice_image = [entry for value in slices for entry in value.memory_image()]
    return (["reset", f"d 0x{gate:X} 0x{handler:X}", f"d 0x{gate + 1:X} 0x0200", f"d 0x{COUNT_ADDRESS:X} 0",
             f"d 0x{WRONG_ADDRESS:X} 0", f"d 0x{INDEX_ADDRESS:X} 0", "d 0xFFFF 1000"]
            + deposit_memory_image(SLICES_ADDRESS, slice_image)
            + deposit_syllables(program, body + [OPCODE_HALT]) + deposit_syllables(handler, handler_code)
            + ["d cgtr 0x50", "d issel 4", "d isp 0x1000", "d fp 0xFFFF", "d sp 0xFFFF",
               *start_device, f"d psw 0x{PSW_SUPERVISOR | PSW_INTERRUPT_ENABLE:X}", f"go 0x{program:X}",
               "e sp psw ssel", f"e 0x{COUNT_ADDRESS:X}-0x{INDEX_ADDRESS:X}"])


def load_slice(number):
    return push(word(SLICES_ADDRESS + 3 * number)) + [0x1D]  # LDCS (TOS)


def interrupts_were_seen(result):
    """The program was interrupted often enough, saw nothing wrong and ended in a proper state."""
    seen, wrong, index = (value for value, _ in result.words(COUNT_ADDRESS, INDEX_ADDRESS))
    # The emulator looks for interrupts after every 64 characters.
    return (seen >= 5 and wrong == 0 and index > 0 and index % 64 == 0 and result.trap is None
            and result.registers["sp"] == 0xFFFF and result.registers["ssel"] == 0
            and result.registers["psw"] & PSW_IN_PROGRESS == 0)


def check_interrupted_compare(binary, report, device):
    """Strings of 65535 characters that differ in the last one. A wrong result ends the program."""
    first, second = 0x20000, 0x30000
    nested = (push(word(first & 0xFFFF)) + push(word(200)) + [OPCODE_MAKE_SLICE]) * 2 + [OPCODE_COMPARE]
    finish = push(word(1), word(WRONG_ADDRESS)) + [OPCODE_STORE_BY_POINTER, OPCODE_HALT]
    one_round = load_slice(0) + load_slice(1) + [OPCODE_COMPARE, 0x54, len(finish)] + finish  # BLSS over `finish`
    commands = interrupted_program_commands(device, [character_slice(first, 0xFFFF), character_slice(second, 0xFFFF)],
                                            one_round, nested)
    commands.insert(1, f"d 0x{second + 0x7FFF:X} 0x0100")
    result = run_commands(binary, commands)
    report.check(f"CMP interrupted by the {device}", interrupts_were_seen(result), result.text[-600:])


def check_interrupted_move(binary, report, device, name):
    """
    Move a long random string up by 3 characters and back down, over itself, again and again.
    A character skipped or moved twice after an interrupt damages the string for good.
    MOVCLAP and MOVCRAP move only the first or last 30000 characters, and pad the rest.
    """
    work, length = 0x30000, 65000
    moved = 30000 if name in PADDED else length
    skipped = length - moved if name in RIGHT_ALIGNED else 0  # even, so the base characters stay the same
    slices = [character_slice(work, length), character_slice(work + 1, length, 1),  # destinations, then sources
              character_slice(work + skipped // 2, moved), character_slice(work + skipped // 2 + 1, moved, 1)]
    nested = push(word(0x340), word(100)) + [OPCODE_MAKE_SLICE] + push(word(0x2F0), word(100)) + [OPCODE_MAKE_SLICE]
    pad_up, pad_down = (push(word(0x55)), push(PADDING_WORD)) if name in PADDED else ([], [])
    move = [MOVES[name], 0x81]  # DLT
    nested += pad_down + move
    one_round = load_slice(1) + load_slice(2) + pad_up + move + load_slice(0) + load_slice(3) + pad_down + move
    text = random.Random(62).randbytes(length)
    with tempfile.NamedTemporaryFile() as file:
        file.write(text)
        file.flush()
        commands = interrupted_program_commands(device, slices, one_round, nested)
        commands.insert(1, f"loadb {file.name} 0x{work:X}")
        result = run_commands(binary, commands + [f"e 0x{work:X}-0x{work + length // 2 - 1:X}"])
    report.check(f"{name} interrupted by the {device}", interrupts_were_seen(result), result.text[:600])
    expected = [(value, TAG_WORD) for value in syllables_to_words((bytes([PADDING]) * skipped + text[skipped:skipped + moved])
                                                               .ljust(length, bytes([PADDING])))]
    report.check(f"the string after {name}s interrupted by the {device}",
                 result.words(work, work + length // 2 - 1) == expected, "the string is damaged")


def check_interrupted_fill(binary, report, device):
    """
    Fill a long string with one character and then another, again and again. A character
    skipped after an interrupt keeps the other one.
    """
    work, length = 0x30000, 65001
    fill = [OPCODE_FILL, 0x81]  # DLT
    nested = push(word(0x340), word(100)) + [OPCODE_MAKE_SLICE] + push(word(0x55)) + fill
    one_round = load_slice(0) + push(word(0x55)) + fill + load_slice(0) + push(PADDING_WORD) + fill
    commands = interrupted_program_commands(device, [character_slice(work, length, 1)], one_round, nested)
    last = work + length // 2
    commands[1:1] = [f"d 0x{work:X} 0xEEEE", f"d 0x{last + 1:X} 0xEEEE"]
    result = run_commands(binary, commands + [f"e 0x{work:X}-0x{last + 1:X}"])
    report.check(f"FILL interrupted by the {device}", interrupts_were_seen(result), result.text[:600])
    got = [value for value, _ in result.words(work, last + 1)]
    expected = [0xEE00 | PADDING] + [PADDING << 8 | PADDING] * (length // 2) + [0xEEEE]
    report.check(f"the string after FILLs interrupted by the {device}", got == expected, "the string is damaged")


def check_get_loop(binary, report):
    """The loop in docs/ARCHITECTURE.md: print a string on the terminal, ending when GETC sets Z."""
    text = b"Hello, world!"
    loop = [0xC1, 0xF0, 0x00, 0x00, 0x0F, 0xA2, 0x30, 0x02, 0x86, 0x55, 0x7B, OPCODE_GET, 0x06, 0x03, 0x53, 0x76]
    program = push(word(AREA), word(len(text))) + [OPCODE_MAKE_SLICE] + loop + [OPCODE_HALT]
    result = run_commands(binary, ["reset"] + deposit_syllables(AREA, text) + deposit_syllables(PROGRAM_ADDRESS, program)
                          + [f"d psw 0x{PSW_SUPERVISOR:X}", f"go 0x{PROGRAM_ADDRESS:X}", "e sp", "e 0xFFFD-0xFFFF"])
    left = character_slice(AREA + len(text) // 2, 0, len(text) % 2)
    report.check("printing a string with GETC", text.decode() in result.text and result.trap is None
                 and result.words(0xFFFD, 0xFFFF) == left.memory_image() and result.registers["sp"] == 0xFFFD,
                 result.text[-600:])


def check_retry_after_page_faults(binary, report):
    """
    CMP on strings whose later pages are missing. The page fault handler maps the page
    that holds the faulting address, counts the fault and returns, which retries CMP.
    """
    gate_table, directory, table, present = 0x50, 0x60, 0x61, 0x8000
    gate = (gate_table << 8) + 2 * (2048 + TRAP_PAGE_NOT_PRESENT)
    handler, fault_count, interrupt_stack_end = 0x200, 0x280, 0x1000
    first, second = 0x30FE, 0x40FE  # 600 characters from here end in the third page
    later_pages = (0x31, 0x32, 0x41, 0x42)
    mapped = (0x01, 0x02, 0x0F, gate >> 8, table, 0x30, 0x40, 0xFF)

    page_entries = word(table << 8).push_syllables()
    count = word(fault_count).push_syllables()
    # First a string CMP of its own, which must not take itself for the interrupted one.
    own_compare = (word(handler).push_syllables() + word(9).push_syllables() + [OPCODE_MAKE_SLICE]) * 2 + [OPCODE_COMPARE]
    handler_code = (own_compare + [0x21, 6] + word(-8).push_syllables() + [0x95, 0xC8]    # LDL FP+6; LDCW -8; LSHL; CVTW: the page
                    + [0x80] + word(present).push_syllables() + [0x8D]      # CPY; LDCW; OR: its page table entry
                    + [0x89] + page_entries + [0x8A, 0x03]                  # SWP; LDCW; ADD; ST by pointer
                    + count + [0x18, 0x82] + count + [0x03, 0x40])          # add 1 to the count; RET

    text = bytes(index % 251 for index in range(600))
    after_all_pages = text[:-1] + b"\xFF"
    in_second_page = text[:100] + b"\xFF" + text[101:]
    for name, destination, source, faults, now_mapped in (
            ("equal", text, text, 4, later_pages),
            ("less at the end", text, after_all_pages, 4, later_pages),
            ("greater at the end", after_all_pages, text, 4, later_pages),
            ("different before the third page", text, in_second_page, 2, (0x31, 0x41))):
        stack = stack_image([BELOW, character_slice(first, len(text)), character_slice(second, len(text))])
        start = STACK_END - len(stack)
        commands = (["reset"] + deposit_memory_image(start, stack)
                    + deposit_syllables(PROGRAM_ADDRESS, [OPCODE_COMPARE, OPCODE_HALT])
                    + deposit_syllables(handler, handler_code) + [f"d 0x{fault_count:X} 0"]
                    + deposit_syllables(first, destination) + deposit_syllables(second, source)
                    + [f"d 0x{gate:X} 0x{handler:X}", f"d 0x{gate + 1:X} 0x0200",
                       f"d 0x{directory << 8:X} 0x{present | table:X}"]
                    + [f"d 0x{(table << 8) + page:X} 0x{present | page:X}" for page in mapped]
                    + [f"d cgtr 0x{gate_table:X}", f"d pdr 0x{directory:X}", f"d isp 0x{interrupt_stack_end:X}",
                       f"d sp 0x{start:X}", f"d psw 0x{PSW_SUPERVISOR | PSW_FLAGS | 0x0020:X}",
                       f"d pc 0x{PROGRAM_ADDRESS:X}",
                       "step 200",  # rather than go: a retry that never succeeds must not hang
                       "e sp psw", "d psw 0x80", f"e 0x{fault_count:X}", f"e 0x{STACK_END - 2:X}-0xFFFF"]
                    + [f"e 0x{(table << 8) + page:X}" for page in later_pages])
        result = run_commands(binary, commands)
        entries = [result.words((table << 8) + page, (table << 8) + page)[0][0] for page in later_pages]
        got = (result.trap, result.stopped_at, result.registers.get("sp"), result.flags(),
               result.words(fault_count, fault_count)[0][0], result.words(STACK_END - 2, STACK_END - 1), entries)
        want = (None, code_location(PROGRAM_ADDRESS + 1, 0), STACK_END - 2, compare_flags(destination, source),
                faults, BELOW.memory_image(), [present | page if page in now_mapped else 0 for page in later_pages])
        first_missing = 4  # each string has 4 characters in its first page
        inside = run_commands(binary, commands[:commands.index("step 200")]
                              + ["step 1", "e sp fp psw", "d psw 0x80", f"e 0x{start - 1:X}",
                                 f"e 0x{interrupt_stack_end - 8:X}-0x{interrupt_stack_end - 1:X}"])
        saved_psw = PSW_SUPERVISOR | PSW_FLAGS | PSW_VIRTUAL_MEMORY | PSW_IN_PROGRESS
        record = Value(TAG_INTERRUPT_RECORD, [PROGRAM_ADDRESS, 0, 0, start - 1, 0, saved_psw]).memory_image()
        report.check(f"handler entered from CMP, {name}",
                     inside.registers["psw"] == saved_psw & ~PSW_IN_PROGRESS | 0x0100
                     and inside.words(start - 1, start - 1) == word(first_missing).memory_image()
                     and inside.words(interrupt_stack_end - 8, interrupt_stack_end - 1)
                     == record + double_word(0x4100).memory_image(), inside.text)
        report.check(f"CMP retried after page faults, {name}", got == want, f"{got}, want {want}: {result.text[-600:]}")


def main():
    binary = binary_from_arguments()
    report = Report("characters")
    cases = make_slice_cases() + stack_overflow_cases() + stack_value_cases() + load_cases() + compare_cases()
    cases += resume_cases()
    for name in MOVES:
        cases += move_cases(name)
    cases += fill_cases() + get_cases() + put_cases() + take_cases() + drop_cases() + append_cases()
    for name in SEARCHES:
        cases += scan_cases(name)
    for case, result in zip(cases, run_cases(binary, [case.commands for case in cases])):
        problems = case.problems(result)
        in_progress = getattr(case, "in_progress", False)
        if (result.registers["psw"] & PSW_IN_PROGRESS != 0) != in_progress:
            problems.append(f"IP should be {int(in_progress)}")
        report.check(case.name, not problems, "; ".join(problems))
    check_get_loop(binary, report)
    check_appending(binary, report)
    check_retry_after_page_faults(binary, report)
    for name in OPCODES:
        check_move_after_page_faults(binary, report, name)
    for device in ("clock", "disk"):
        check_interrupted_compare(binary, report, device)
        for name in MOVES:
            check_interrupted_move(binary, report, device, name)
        check_interrupted_fill(binary, report, device)
        for name in SEARCHES:
            check_interrupted_scan(binary, report, device, name)
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
