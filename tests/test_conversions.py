"""
Tests for the conversions, opcodes C8-CE.

Each case puts its source value on the stack, runs one conversion and
halts, then checks the result, the flags and the MCR.

Conversions to an integer (CVTW, CVTWU, CVTL, CVTLU) are checked against a
reference for every integer and float source type, under three rounding
modes: they must truncate whatever the mode, and must raise no
floating-point exception, so the MCR stays as it was.

Conversions to a float (CVTSF, CVTDF, CVTEF) are checked with listed cases,
including rounding, exceptions and the floating-point trap.
"""

from acr200 import *

OPCODE_CONVERT_TO_WORD = 0xC8                   # CVTW
OPCODE_CONVERT_TO_UNSIGNED_WORD = 0xC9          # CVTWU
OPCODE_CONVERT_TO_DOUBLE_WORD = 0xCA            # CVTL
OPCODE_CONVERT_TO_UNSIGNED_DOUBLE_WORD = 0xCB   # CVTLU
OPCODE_CONVERT_TO_FLOAT_32 = 0xCC               # CVTSF
OPCODE_CONVERT_TO_FLOAT_64 = 0xCD               # CVTDF
OPCODE_CONVERT_TO_FLOAT_80 = 0xCE               # CVTEF

# MCR values: all exceptions masked, with each rounding mode (bits 11-12).
MCR_ROUND_NEAREST = 0x03E0
MCR_ROUND_DOWN = 0x03E8
MCR_ROUND_UP = 0x03F0
MCR_INVALID_UNMASKED = 0x01E0
MCR_INEXACT_UNMASKED = 0x03C0

# Last-exception codes (MCR bits 13-15).
EXCEPTION_INVALID = 1
EXCEPTION_OVERFLOW = 3
EXCEPTION_INEXACT = 5

TYPE_ERROR = "type error"
FLOATING_POINT_TRAP = "floating-point trap"

# (mnemonic, opcode, bits, signed)
INTEGER_CONVERSIONS = [
    ("CVTW", OPCODE_CONVERT_TO_WORD, 16, True),
    ("CVTWU", OPCODE_CONVERT_TO_UNSIGNED_WORD, 16, False),
    ("CVTL", OPCODE_CONVERT_TO_DOUBLE_WORD, 32, True),
    ("CVTLU", OPCODE_CONVERT_TO_UNSIGNED_DOUBLE_WORD, 32, False),
]

INTEGER_SOURCES = {
    16: [0, 1, 0x7FFF, 0x8000, 0xFFFF],
    32: [0, 1, 0x7FFF, 0x8000, 0xFFFF, 0xFFFF8000, 0xFFFF7FFF, 0x10000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF],
}

FLOAT_SOURCES = [0.0, -0.0, 0.5, -0.5, 1.5, -1.5, 1.0, -1.0, 32767.9, 32768.0, -32768.9, -32769.0,
                 65535.5, 65536.0, 2147483647.0, 2147483648.0, -2147483648.0, -2147483649.0,
                 4294967295.0, 4294967296.0, 1e10, -1e10, math.inf, -math.inf, math.nan]

QUIET_NANS = {
    TAG_FLOAT_32: float32_from_bits(0x7FC00000),
    TAG_FLOAT_64: float64_from_bits(0x7FF8000000000000),
    TAG_FLOAT_80: float80_from_parts(0x7FFF, 0xC000000000000000),
}


def make_float(tag, number):
    if math.isnan(number):
        return QUIET_NANS[tag]
    if tag == TAG_FLOAT_32:
        return float32(number)
    if tag == TAG_FLOAT_64:
        return float64(number)
    return float80(number)


def value_of_float(tag, number):
    """The number a float source really holds (float32 rounds some of the sources)."""
    if tag == TAG_FLOAT_32 and math.isfinite(number):
        return struct.unpack("<f", struct.pack("<f", number))[0]
    return number


def reference_integer_conversion(source_bits, source_number, target_bits, target_signed):
    """Result and in-range for an integer source (see docs/ARCHITECTURE.md)."""
    if target_bits >= source_bits:
        if target_bits == source_bits:
            return source_number, True
        if target_signed:
            return sign_extend(source_number, source_bits, target_bits), True
        return source_number, True  # zero-extended
    # Double word to word: keep the low 16 bits.
    result = source_number & 0xFFFF
    if target_signed:
        in_range = -32768 <= signed(source_number, 32) <= 32767
    else:
        in_range = source_number >> 16 == 0
    return result, in_range


def reference_float_to_integer(number, target_bits, target_signed):
    """Truncate toward zero and saturate; a NaN gives 0 and is out of range."""
    if target_signed:
        lowest, highest = -(1 << (target_bits - 1)), (1 << (target_bits - 1)) - 1
    else:
        lowest, highest = 0, (1 << target_bits) - 1
    if math.isnan(number):
        return 0, False
    if number == math.inf:
        truncated = highest + 1
    elif number == -math.inf:
        truncated = lowest - 1
    else:
        truncated = math.trunc(number)
    saturated = min(max(truncated, lowest), highest)
    return saturated & ((1 << target_bits) - 1), saturated == truncated


class Case:
    def __init__(self, name, source, opcode, expected, flags=(0, 0, 0, 0),
                 starting_mcr=MCR_ROUND_NEAREST, expected_mcr=None):
        self.name = name
        self.source = source
        self.opcode = opcode
        self.expected = expected  # a Value, TYPE_ERROR or FLOATING_POINT_TRAP
        self.flags = flags
        self.starting_mcr = starting_mcr
        self.expected_mcr = starting_mcr if expected_mcr is None else expected_mcr

    def commands(self):
        stack = self.source.memory_image()
        base = STACK_END - len(stack)
        commands = ["reset"] + deposit_memory_image(base, stack)
        commands += deposit_syllables(PROGRAM_ADDRESS, [self.opcode, OPCODE_HALT])
        commands += [f"d sp 0x{base:X}", f"d mcr 0x{self.starting_mcr:04X}",
                     f"d psw 0x{PSW_SUPERVISOR:04X}", f"go 0x{PROGRAM_ADDRESS:X}",
                     "e psw sp mcr 0xFFF8-0xFFFF"]
        return commands


def integer_conversion_cases():
    cases = []
    for mnemonic, opcode, target_bits, target_signed in INTEGER_CONVERSIONS:
        def expect(name, source, result, in_range, starting_mcr=MCR_ROUND_NEAREST):
            overflow = int(target_signed and not in_range)
            carry = int(not target_signed and not in_range)
            flags = negative_and_zero(result, target_bits) + (overflow, carry)
            cases.append(Case(name, source, opcode, integer(result, target_bits), flags, starting_mcr))

        for source_bits in (16, 32):
            for number in INTEGER_SOURCES[source_bits]:
                result, in_range = reference_integer_conversion(source_bits, number, target_bits, target_signed)
                expect(f"{mnemonic} {number:X}/{source_bits}", integer(number, source_bits), result, in_range)

        for tag in (TAG_FLOAT_32, TAG_FLOAT_64, TAG_FLOAT_80):
            for number in FLOAT_SOURCES:
                held = value_of_float(tag, number)
                result, in_range = reference_float_to_integer(held, target_bits, target_signed)
                for mcr in (MCR_ROUND_NEAREST, MCR_ROUND_DOWN, MCR_ROUND_UP):
                    expect(f"{mnemonic} float tag {tag} {number} MCR {mcr:04X}", make_float(tag, number),
                           result, in_range, mcr)

        # A signalling NaN still raises nothing: it is just out of range.
        expect(f"{mnemonic} signalling NaN", float32_from_bits(0x7FA00000), 0, False, MCR_INVALID_UNMASKED)
    return cases


def float_conversion_cases():
    to_32, to_64, to_80 = OPCODE_CONVERT_TO_FLOAT_32, OPCODE_CONVERT_TO_FLOAT_64, OPCODE_CONVERT_TO_FLOAT_80
    negative, positive, zero = (1, 0, 0, 0), (0, 0, 0, 0), (0, 1, 0, 0)
    inexact = MCR_ROUND_NEAREST | EXCEPTION_INEXACT
    return [
        # Integers are signed; a word always converts exactly.
        Case("CVTSF word -1", word(0xFFFF), to_32, float32(-1.0), negative),
        Case("CVTDF word 7FFF", word(0x7FFF), to_64, float64(32767.0), positive),
        Case("CVTEF word 8000", word(0x8000), to_80, float80(-32768.0), negative),
        Case("CVTEF word 0", word(0), to_80, float80(0.0), zero),
        Case("CVTDF double word 80000000", double_word(0x80000000), to_64, float64(-2147483648.0), negative),
        Case("CVTEF double word 7FFFFFFF", double_word(0x7FFFFFFF), to_80, float80(2147483647.0), positive),
        # A double word may need rounding to fit a float32.
        Case("CVTSF 01000001 to nearest", double_word(0x01000001), to_32, float32(16777216.0), positive,
             MCR_ROUND_NEAREST, inexact),
        Case("CVTSF 01000001 rounding up", double_word(0x01000001), to_32, float32(16777218.0), positive,
             MCR_ROUND_UP, MCR_ROUND_UP | EXCEPTION_INEXACT),
        Case("CVTDF 01000001 is exact", double_word(0x01000001), to_64, float64(16777217.0), positive),
        # Widening is exact; the same type is copied.
        Case("CVTDF float32 1.5", float32(1.5), to_64, float64(1.5), positive),
        Case("CVTEF float32 -1.5", float32(-1.5), to_80, float80(-1.5), negative),
        Case("CVTEF float64 0.1", float64(0.1), to_80, float80(0.1), positive),
        Case("CVTSF float32 copied", float32(2.5), to_32, float32(2.5), positive),
        Case("CVTDF float64 -0", float64(-0.0), to_64, float64(-0.0), (1, 1, 0, 0)),
        # Narrowing rounds as the MCR says and raises exceptions.
        Case("CVTSF float64 0.1", float64(0.1), to_32, float32(0.1), positive, MCR_ROUND_NEAREST, inexact),
        Case("CVTDF float80 1", float80(1.0), to_64, float64(1.0), positive),
        Case("CVTSF float64 1e300 overflows", float64(1e300), to_32, float32_from_bits(0x7F800000), positive,
             MCR_ROUND_NEAREST, MCR_ROUND_NEAREST | EXCEPTION_OVERFLOW),
        # A signalling NaN is quieted and raises invalid.
        Case("CVTDF signalling NaN", float32_from_bits(0x7FA00000), to_64, float64_from_bits(0x7FFC000000000000),
             positive, MCR_ROUND_NEAREST, MCR_ROUND_NEAREST | EXCEPTION_INVALID),
        # An unmasked exception is recorded, then traps with the stack unchanged.
        Case("CVTDF signalling NaN, invalid unmasked", float32_from_bits(0x7FA00000), to_64, FLOATING_POINT_TRAP,
             positive, MCR_INVALID_UNMASKED, MCR_INVALID_UNMASKED | EXCEPTION_INVALID),
        Case("CVTSF 01000001, inexact unmasked", double_word(0x01000001), to_32, FLOATING_POINT_TRAP,
             positive, MCR_INEXACT_UNMASKED, MCR_INEXACT_UNMASKED | EXCEPTION_INEXACT),
    ]


def type_error_cases():
    activation_record = Value(TAG_ACTIVATION_RECORD, [0x200, 0, 0])
    cases = []
    for opcode in range(OPCODE_CONVERT_TO_WORD, OPCODE_CONVERT_TO_FLOAT_80 + 1):
        cases.append(Case(f"activation record {opcode:X}", activation_record, opcode, TYPE_ERROR))
    return cases


def main():
    binary = binary_from_arguments()
    cases = integer_conversion_cases() + float_conversion_cases() + type_error_cases()
    results = run_cases(binary, [case.commands() for case in cases])

    report = Report("conversions")
    for case, result in zip(cases, results):
        if case.expected == TYPE_ERROR:
            expected_value, expected_trap = case.source, TRAP_TYPE_ERROR
        elif case.expected == FLOATING_POINT_TRAP:
            expected_value, expected_trap = case.source, TRAP_FLOATING_POINT
        else:
            expected_value, expected_trap = case.expected, None

        expected_image = expected_value.memory_image()
        stack = result.words(STACK_END - len(expected_image), STACK_END - 1)
        stack_pointer = result.registers["sp"]
        flags_ok = expected_trap is not None or result.flags() == case.flags
        passed = (stack == expected_image
                  and stack_pointer == (STACK_END - len(expected_image)) & 0xFFFF
                  and flags_ok
                  and result.registers["mcr"] == case.expected_mcr
                  and result.trap == expected_trap)
        report.check(case.name, passed,
                     f"got {describe_image(stack)} sp {stack_pointer:04X} flags {result.flags()} "
                     f"mcr {result.registers['mcr']:04X} trap {result.trap}; "
                     f"want {describe_image(expected_image)} flags {case.flags} "
                     f"mcr {case.expected_mcr:04X} trap {expected_trap}")
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
