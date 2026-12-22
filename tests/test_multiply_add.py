"""
Tests for FMAD (91), fused multiply-add.

The stack holds the addend, the multiplicand and, on top, the multiplier;
the result, addend + multiplicand * multiplier, replaces the addend.

Integers are checked against MUL-then-ADD arithmetic, with V and C set by an
overflow in either step. Floats are checked against an independent
reference: the exact value is computed with Python fractions, then rounded
once by the IEEE rules below. Random cases, many built to cancel nearly
completely, run under all four rounding modes; float80 is the format that
matters most, since its multiply-add is the emulator's own code rather
than SoftFloat's.
"""

import random
from fractions import Fraction

from acr200 import *

OPCODE_FUSED_MULTIPLY_ADD = 0x91

MARKER = word(0x7777)
STARTING_PSW = PSW_SUPERVISOR | PSW_FLAGS  # flags left alone show as 1 1 1 1
TYPE_ERROR = "type error"
FLOATING_POINT_TRAP = "floating-point trap"
RANDOM_SEED = 200
RANDOM_CASES_PER_MODE = 400

# MCR: all exceptions masked, with each rounding mode.
ROUND_NEAREST, ROUND_DOWN, ROUND_UP, ROUND_TOWARD_ZERO = 0, 1, 2, 3
MCR_FOR_MODE = {mode: 0x03E0 | (mode << 3) for mode in range(4)}
MCR_UNMASK_INEXACT = 0x0020
MODE_NAMES = {ROUND_NEAREST: "nearest", ROUND_DOWN: "down", ROUND_UP: "up", ROUND_TOWARD_ZERO: "toward zero"}

# Last-exception codes, in the order the MCR reports the first raised.
EXCEPTION_INVALID, EXCEPTION_OVERFLOW, EXCEPTION_UNDERFLOW, EXCEPTION_INEXACT = 1, 3, 4, 5


# ---- IEEE formats ----------------------------------------------------------------

class FloatFormat:
    """A binary format: `precision` significand bits, `exponent_bits` exponent bits."""

    def __init__(self, name, tag, precision, exponent_bits, explicit_integer_bit):
        self.name = name
        self.tag = tag
        self.precision = precision
        self.exponent_bits = exponent_bits
        self.explicit_integer_bit = explicit_integer_bit
        self.bias = (1 << (exponent_bits - 1)) - 1
        self.maximum_field = (1 << exponent_bits) - 1
        self.fraction_bits = precision - 1

    # A finite value is significand * 2^(field - bias - fraction_bits), field >= 1.

    def scale_of(self, field):
        return max(field, 1) - self.bias - self.fraction_bits

    def encode(self, negative, field, significand):
        """A Value from the sign, exponent field and significand (integer bit included)."""
        if self.explicit_integer_bit:
            return float80_from_parts((negative << 15) | field, significand)
        fraction = significand & ((1 << self.fraction_bits) - 1)
        bits = (negative << (self.exponent_bits + self.fraction_bits)) | (field << self.fraction_bits) | fraction
        return Value(self.tag, split_into_words(bits, (1 + self.exponent_bits + self.fraction_bits) // 16))

    def decode(self, value):
        """(negative, field, significand with the integer bit) from a Value."""
        if self.explicit_integer_bit:
            sign_and_exponent = value.words[4]
            return sign_and_exponent >> 15, sign_and_exponent & 0x7FFF, join_words(value.words[:4])
        bits = join_words(value.words)
        negative = bits >> (self.exponent_bits + self.fraction_bits)
        field = (bits >> self.fraction_bits) & self.maximum_field
        significand = bits & ((1 << self.fraction_bits) - 1)
        if field != 0:
            significand |= 1 << self.fraction_bits
        return negative, field, significand

    def is_nan(self, value):
        negative, field, significand = self.decode(value)
        return field == self.maximum_field and significand & ((1 << self.fraction_bits) - 1) != 0

    def exact(self, value):
        """The exact value of a finite float, as a Fraction, and its sign (for zeros)."""
        negative, field, significand = self.decode(value)
        magnitude = Fraction(significand) * Fraction(2) ** self.scale_of(field)
        return (-magnitude if negative else magnitude), negative

    def infinity(self, negative):
        return self.encode(negative, self.maximum_field, 1 << self.fraction_bits if self.explicit_integer_bit else 0)

    def largest_finite(self, negative):
        return self.encode(negative, self.maximum_field - 1, (1 << self.precision) - 1)

    def zero(self, negative):
        return self.encode(negative, 0, 0)

    def round(self, exact, mode):
        """
        Round a nonzero Fraction once. Returns (Value, raised exceptions as a set).
        Tininess is detected after rounding, as on x86.
        """
        negative = exact < 0
        magnitude = abs(exact)

        def round_integer(quotient):
            """Round a positive Fraction to an integer in the direction `mode` gives for this sign."""
            floor = quotient.numerator // quotient.denominator
            remainder = quotient - floor
            if remainder == 0:
                return floor
            if mode == ROUND_NEAREST:
                if remainder > Fraction(1, 2) or (remainder == Fraction(1, 2) and floor % 2 == 1):
                    return floor + 1
                return floor
            if mode == ROUND_TOWARD_ZERO:
                return floor
            away_from_zero = (mode == ROUND_UP) != negative
            return floor + 1 if away_from_zero else floor

        # The exponent field the value would have with an unbounded exponent range.
        field = magnitude.numerator.bit_length() - magnitude.denominator.bit_length() + self.bias
        while magnitude >= Fraction(2) ** (field + 1 - self.bias):
            field += 1
        while magnitude < Fraction(2) ** (field - self.bias):
            field -= 1

        # Tininess: rounded to full precision with an unbounded exponent, below the smallest normal?
        unbounded = round_integer(magnitude / Fraction(2) ** (field - self.bias - self.fraction_bits))
        unbounded_field = field + (1 if unbounded == 1 << self.precision else 0)
        tiny = unbounded_field < 1

        quantum_field = max(field, 1)
        significand = round_integer(magnitude / Fraction(2) ** self.scale_of(quantum_field))
        inexact = significand * Fraction(2) ** self.scale_of(quantum_field) != magnitude
        if significand == 1 << self.precision:
            significand >>= 1
            quantum_field += 1
        result_field = quantum_field if significand >> self.fraction_bits else 0

        exceptions = set()
        if inexact:
            exceptions.add(EXCEPTION_INEXACT)
            if tiny:
                exceptions.add(EXCEPTION_UNDERFLOW)
        if result_field >= self.maximum_field:
            exceptions |= {EXCEPTION_OVERFLOW, EXCEPTION_INEXACT}
            overflow_to_infinity = (mode == ROUND_NEAREST
                                    or (mode == ROUND_UP and not negative)
                                    or (mode == ROUND_DOWN and negative))
            if overflow_to_infinity:
                return self.infinity(negative), exceptions
            return self.largest_finite(negative), exceptions
        return self.encode(negative, result_field, significand), exceptions


FLOAT_32 = FloatFormat("float32", TAG_FLOAT_32, 24, 8, False)
FLOAT_64 = FloatFormat("float64", TAG_FLOAT_64, 53, 11, False)
FLOAT_80 = FloatFormat("float80", TAG_FLOAT_80, 64, 15, True)
FORMATS = {format.tag: format for format in (FLOAT_32, FLOAT_64, FLOAT_80)}


def reference_float_multiply_add(multiplicand, multiplier, addend, mode):
    """The expected result and MCR last-exception code for finite operands."""
    result_format = FORMATS[addend.tag]
    product, product_negative_zero = FORMATS[multiplicand.tag].exact(multiplicand)
    factor, factor_negative_zero = FORMATS[multiplier.tag].exact(multiplier)
    addition, addend_negative = result_format.exact(addend)
    exact = product * factor + addition
    if exact != 0:
        result, exceptions = result_format.round(exact, mode)
        return result, min(exceptions) if exceptions else 0
    # An exact zero: zeros of the same sign keep it; otherwise +0 (-0 rounding down).
    product_negative = (product < 0 or (product == 0 and product_negative_zero)) != \
                       (factor < 0 or (factor == 0 and factor_negative_zero))
    if product * factor == 0 and addition == 0 and product_negative == addend_negative:
        return result_format.zero(addend_negative), 0
    return result_format.zero(mode == ROUND_DOWN), 0


# ---- Cases ------------------------------------------------------------------------

class Case:
    def __init__(self, name, operands, expected, flags=None, mcr=MCR_FOR_MODE[ROUND_NEAREST], expected_mcr=None):
        """operands: [addend, multiplicand, multiplier], pushed in that order."""
        self.name = name
        self.operands = operands
        self.expected = expected  # a Value, TYPE_ERROR or FLOATING_POINT_TRAP
        self.flags = flags        # (N, Z, V, C), or None to work them out for a float result
        self.mcr = mcr
        self.expected_mcr = mcr if expected_mcr is None else expected_mcr

    def expected_stack(self):
        if self.expected in (TYPE_ERROR, FLOATING_POINT_TRAP):
            return stack_image([MARKER] + self.operands)
        return stack_image([MARKER, self.expected])

    def commands(self):
        stack = stack_image([MARKER] + self.operands)
        base = STACK_END - len(stack)
        commands = ["reset"] + deposit_memory_image(base, stack)
        commands += deposit_syllables(PROGRAM_ADDRESS, [OPCODE_FUSED_MULTIPLY_ADD, OPCODE_HALT])
        commands += [f"d sp 0x{base:X}", f"d mcr 0x{self.mcr:04X}", f"d psw 0x{STARTING_PSW:04X}",
                     f"go 0x{PROGRAM_ADDRESS:X}"]
        expected_base = STACK_END - len(self.expected_stack())
        commands += [f"e psw sp mcr 0x{expected_base:X}-0xFFFF"]
        return commands


def float_case(name, addend, multiplicand, multiplier, mode=ROUND_NEAREST):
    """A case whose result comes from the reference (finite operands only)."""
    expected, exception = reference_float_multiply_add(multiplicand, multiplier, addend, mode)
    mcr = MCR_FOR_MODE[mode]
    return Case(name, [addend, multiplicand, multiplier], expected, None, mcr, mcr | exception)


def integer_cases():
    numbers = {16: [0, 1, 3, 0x7FFF, 0x8000, 0xFFFF], 32: [0, 1, 0x10000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF]}
    cases = []
    for addend_bits in (16, 32):
        for multiplicand_bits in [bits for bits in (16, 32) if bits <= addend_bits]:
            for multiplier_bits in [bits for bits in (16, 32) if bits <= multiplicand_bits]:
                for addend_number in numbers[addend_bits]:
                    for multiplicand_number in numbers[multiplicand_bits]:
                        for multiplier_number in numbers[multiplier_bits]:
                            # MUL at the multiplicand's width, then ADD at the addend's.
                            factor = sign_extend(multiplier_number, multiplier_bits, multiplicand_bits)
                            mask = (1 << multiplicand_bits) - 1
                            product = (multiplicand_number * factor) & mask
                            product_overflow = (signed(multiplicand_number, multiplicand_bits)
                                                * signed(factor, multiplicand_bits)) != signed(product, multiplicand_bits)
                            product_carry = multiplicand_number * factor > mask
                            widened = sign_extend(product, multiplicand_bits, addend_bits)
                            total = addend_number + widened
                            result = total & ((1 << addend_bits) - 1)
                            sum_overflow = signed(addend_number, addend_bits) + signed(widened, addend_bits) \
                                != signed(result, addend_bits)
                            sum_carry = total >> addend_bits != 0
                            flags = negative_and_zero(result, addend_bits) + (
                                int(product_overflow or sum_overflow), int(product_carry or sum_carry))
                            name = (f"{addend_number:X}/{addend_bits} + {multiplicand_number:X}/{multiplicand_bits}"
                                    f" * {multiplier_number:X}/{multiplier_bits}")
                            operands = [integer(addend_number, addend_bits), integer(multiplicand_number, multiplicand_bits),
                                        integer(multiplier_number, multiplier_bits)]
                            cases.append(Case(name, operands, integer(result, addend_bits), flags))
    return cases


def type_error_cases():
    a_word, a_double_word, a_float32, a_float64 = word(2), double_word(3), float32(1.0), float64(1.0)
    record = Value(TAG_ACTIVATION_RECORD, [0x200, 0, 0])
    cases = [
        Case("multiplier wider than multiplicand", [a_double_word, a_word, a_double_word], TYPE_ERROR),
        Case("multiplicand wider than addend", [a_word, a_double_word, a_word], TYPE_ERROR),
        Case("float multiplicand wider than addend", [a_float32, a_float64, a_float32], TYPE_ERROR),
        Case("integer addend with float factors", [a_double_word, a_float32, a_float32], TYPE_ERROR),
        Case("float addend with an integer factor", [a_float64, a_float32, a_word], TYPE_ERROR),
        Case("activation record as addend", [record, a_word, a_word], TYPE_ERROR),
        Case("activation record as multiplier", [a_word, a_word, record], TYPE_ERROR),
    ]
    for case in cases:
        case.flags = (1, 1, 1, 1)
    return cases


def special_float_cases():
    quiet_nan_1 = float80_from_parts(0x7FFF, 0xC000000000000001)
    quiet_nan_2 = float80_from_parts(0x7FFF, 0xC000000000000002)
    quiet_nan_3 = float80_from_parts(0x7FFF, 0xC000000000000003)
    signalling_nan = float80_from_parts(0x7FFF, 0xA000000000000000)
    default_nan = float80_from_parts(0xFFFF, 0xC000000000000000)
    infinity, minus_infinity = float80(math.inf), float80(-math.inf)
    nearest = MCR_FOR_MODE[ROUND_NEAREST]
    invalid = nearest | EXCEPTION_INVALID
    nan_flags = (0, 0, 0, 0)

    cases = [
        # NaNs: SoftFloat's x86 rules, checking the multiplicand, multiplier and addend.
        Case("float80 NaN multiplicand", [quiet_nan_3, quiet_nan_1, float80(1.0)], quiet_nan_3, nan_flags),
        Case("float80 NaN addend", [quiet_nan_3, float80(2.0), float80(1.0)], quiet_nan_3, nan_flags),
        Case("float80 signalling NaN is quieted", [float80(1.0), signalling_nan, float80(1.0)],
             float80_from_parts(0x7FFF, 0xE000000000000000), nan_flags, nearest, invalid),
        Case("float80 infinity times zero", [float80(1.0), infinity, float80(0.0)], default_nan,
             nan_flags, nearest, invalid),
        Case("float80 infinity minus infinity", [minus_infinity, infinity, float80(2.0)], default_nan,
             nan_flags, nearest, invalid),
        Case("float80 infinity plus infinity", [infinity, infinity, float80(2.0)], infinity, (0, 0, 0, 0)),
        Case("float80 infinite product", [float80(5.0), minus_infinity, float80(2.0)], minus_infinity, (1, 0, 0, 0)),
        Case("float80 infinite addend", [minus_infinity, float80(3.0), float80(2.0)], minus_infinity, (1, 0, 0, 0)),
        # Exact cancellation gives +0, or -0 rounding down; a zero product leaves the addend.
        Case("float80 cancels to +0", [float80(-6.0), float80(3.0), float80(2.0)], float80(0.0), (0, 1, 0, 0)),
        Case("float80 cancels to -0 rounding down", [float80(-6.0), float80(3.0), float80(2.0)], float80(-0.0),
             (1, 1, 0, 0), MCR_FOR_MODE[ROUND_DOWN]),
        Case("float80 -0 + 0 * -1", [float80(-0.0), float80(0.0), float80(-1.0)], float80(-0.0), (1, 1, 0, 0)),
        Case("float80 zero product leaves a denormal addend", [float80_from_parts(0, 1), float80(0.0), float80(7.0)],
             float80_from_parts(0, 1), (0, 0, 0, 0)),
        # The same for float64, from SoftFloat.
        Case("float64 infinity times zero", [float64(1.0), float64(math.inf), float64(0.0)],
             float64_from_bits(0xFFF8000000000000), nan_flags, nearest, invalid),
        # An unmasked exception traps with the stack unchanged; the MCR still records it.
        Case("float80 inexact unmasked", [float80(1.0), float80_from_parts(0x3FFD, 0xAAAAAAAAAAAAAAAB), float80(3.0)],
             FLOATING_POINT_TRAP,
             None, nearest & ~MCR_UNMASK_INEXACT, (nearest & ~MCR_UNMASK_INEXACT) | EXCEPTION_INEXACT),
    ]
    return cases


def listed_float_cases():
    one_third_64 = float64(1.0 / 3.0)
    return [
        float_case("float32 1 + 2 * 3", float32(1.0), float32(2.0), float32(3.0)),
        float_case("float64 rounded once", float64(-1.0), one_third_64, float64(3.0)),
        # Promotion: float32 factors, multiplied exactly in float64.
        float_case("float32 factors, float64 addend", float64(1.0), float32(16777215.0), float32(16777215.0)),
        float_case("float32 multiplier, float80 rest", float80(-1.0), float80(1.0 / 3.0), float32(3.0)),
        float_case("float64 factors, float80 addend", float80(0.0), float64(1.1), float64(1.1)),
        # The case MUL then ADD gets wrong: (1 + 2^-63)^2 - (1 + 2^-62).
        float_case("float80 needs the full product",
                   float80_from_parts(0xBFFF, (1 << 63) | 2), float80_from_parts(0x3FFF, (1 << 63) | 1),
                   float80_from_parts(0x3FFF, (1 << 63) | 1)),
        # Overflow and underflow.
        float_case("float80 overflows", float80(1.0), float80_from_parts(0x7FFE, 1 << 63), float80(2.0)),
        float_case("float80 overflows rounding toward zero", float80(1.0), float80_from_parts(0x7FFE, 1 << 63),
                   float80(2.0), ROUND_TOWARD_ZERO),
        float_case("float80 underflows", float80(0.0), float80_from_parts(0x0001, (1 << 63) | 1), float80(0.75)),
        float_case("float80 denormal factor", float80(0.0), float80_from_parts(0x0000, 3), float80(0.5)),
    ]


def random_float80(rng, exponent_low, exponent_high):
    negative = rng.getrandbits(1)
    exponent = rng.randint(exponent_low, exponent_high)
    significand = (1 << 63) | rng.getrandbits(63)
    return float80_from_parts((negative << 15) | exponent, significand)


def random_float_cases(rng):
    cases = []
    for mode in (ROUND_NEAREST, ROUND_DOWN, ROUND_UP, ROUND_TOWARD_ZERO):
        for index in range(RANDOM_CASES_PER_MODE):
            kind = index % 4
            if kind == 0:
                # Unrelated values of similar size.
                multiplicand = random_float80(rng, 0x3FF0, 0x400F)
                multiplier = random_float80(rng, 0x3FF0, 0x400F)
                addend = random_float80(rng, 0x3FE0, 0x402F)
            elif kind in (1, 2):
                # Near-total cancellation: the addend is minus the rounded product, nudged.
                multiplicand = random_float80(rng, 0x3FF0, 0x400F)
                multiplier = random_float80(rng, 0x3FF0, 0x400F)
                product, _ = FLOAT_80.exact(multiplicand)
                factor, _ = FLOAT_80.exact(multiplier)
                rounded, _ = FLOAT_80.round(-(product * factor), ROUND_NEAREST)
                negative, field, significand = FLOAT_80.decode(rounded)
                significand += rng.randint(-3, 3) if kind == 2 else 0
                if significand >> 64 or not significand >> 63:
                    significand = (1 << 63) | 1
                addend = float80_from_parts((negative << 15) | field, significand)
            else:
                # Extreme exponents: a product near the overflow or the underflow edge,
                # and an addend that is huge, ordinary or tiny.
                multiplicand = random_float80(rng, 0x3FFF - 0x2000, 0x3FFF + 0x2000)
                if rng.random() < 0.5:
                    product_exponent = rng.randint(0x7FFE - 4, 0x7FFE + 2)
                else:
                    product_exponent = rng.randint(-70, 4)
                multiplier_exponent = product_exponent - (multiplicand.words[4] & 0x7FFF) + 0x3FFF
                multiplier_exponent = min(max(multiplier_exponent, 1), 0x7FFE)  # finite
                multiplier = random_float80(rng, multiplier_exponent, multiplier_exponent)
                addend = random_float80(rng, 0x0001, 0x7FFE) if rng.random() < 0.5 else random_float80(rng, 1, 70)
            cases.append(float_case(f"random float80 {MODE_NAMES[mode]} #{index}", addend, multiplicand,
                                    multiplier, mode))

        # float64 with float32 factors: SoftFloat's f64_mulAdd after an exact promotion.
        for index in range(RANDOM_CASES_PER_MODE // 4):
            multiplicand = float32(rng.uniform(-1e6, 1e6))
            multiplier = float32(rng.uniform(-1e6, 1e6))
            addend = float64(-(struct.unpack("<f", struct.pack("<f", rng.uniform(-1e6, 1e6)))[0]) * rng.uniform(-1e6, 1e6))
            cases.append(float_case(f"random float64 {MODE_NAMES[mode]} #{index}", addend, multiplicand,
                                    multiplier, mode))
    return cases


def main():
    binary = binary_from_arguments()
    rng = random.Random(RANDOM_SEED)
    cases = integer_cases() + type_error_cases() + special_float_cases() + listed_float_cases() + random_float_cases(rng)
    results = run_cases(binary, [case.commands() for case in cases])

    report = Report("multiply-add")
    for case, result in zip(cases, results):
        expected_stack = case.expected_stack()
        stack = result.words(STACK_END - len(expected_stack), STACK_END - 1)
        expected_trap = {TYPE_ERROR: TRAP_TYPE_ERROR, FLOATING_POINT_TRAP: TRAP_FLOATING_POINT}.get(
            case.expected if isinstance(case.expected, str) else None)

        expected_flags = case.flags
        if expected_flags is None and isinstance(case.expected, Value):
            result_format = FORMATS[case.expected.tag]
            if result_format.is_nan(case.expected):
                expected_flags = (0, 0, 0, 0)
            else:
                negative, field, significand = result_format.decode(case.expected)
                expected_flags = (negative, int(significand == 0), 0, 0)
        flags_ok = expected_flags is None or result.flags() == expected_flags

        passed = (stack == expected_stack and flags_ok
                  and result.registers["mcr"] == case.expected_mcr
                  and result.trap == expected_trap)
        report.check(case.name, passed,
                     f"got {describe_image(stack)} flags {result.flags()} mcr {result.registers['mcr']:04X} "
                     f"trap {result.trap}; want {describe_image(expected_stack)} flags {expected_flags} "
                     f"mcr {case.expected_mcr:04X} trap {expected_trap}")
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
