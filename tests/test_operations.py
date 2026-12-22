"""
Tests for the stack, arithmetic and logic instructions, opcodes 80-90 and 92-97.

Each case pushes its operands with load-constant instructions on top of a
marker word, runs one instruction and halts, then checks the stack from SP
to the end of memory and the flags. The PSW starts with N, Z, V and C all
set, so an instruction that leaves the flags alone shows 1 1 1 1.

A case that expects a trap (a type error, or an integer divide by zero)
checks that the stack is unchanged.
"""

from acr200 import *

OPCODE_COPY = 0x80
OPCODE_DELETE = 0x81
OPCODE_INCREMENT = 0x82
OPCODE_DECREMENT = 0x83
OPCODE_COMPLEMENT = 0x84
OPCODE_NEGATE = 0x85
OPCODE_TEST = 0x86
OPCODE_COPY_PAIR = 0x87
OPCODE_DELETE_PAIR = 0x88
OPCODE_SWAP = 0x89
OPCODE_ADD = 0x8A
OPCODE_SUBTRACT = 0x8B
OPCODE_AND = 0x8C
OPCODE_OR = 0x8D
OPCODE_XOR = 0x8E
OPCODE_COMPARE = 0x8F
OPCODE_MULTIPLY = 0x90
OPCODE_DIVIDE = 0x92
OPCODE_REMAINDER = 0x93
OPCODE_ARITHMETIC_SHIFT = 0x94
OPCODE_LOGICAL_SHIFT = 0x95
OPCODE_ROTATE = 0x96
OPCODE_ROTATE_THROUGH_CARRY = 0x97

MARKER = word(0x7777)
FLAGS_UNCHANGED = (1, 1, 1, 1)
STARTING_PSW = PSW_SUPERVISOR | PSW_FLAGS
TYPE_ERROR = "type error"
DIVIDE_BY_ZERO = "divide by zero"
TRAP_FOR_OUTCOME = {TYPE_ERROR: TRAP_TYPE_ERROR, DIVIDE_BY_ZERO: TRAP_DIVIDE_BY_ZERO}

INTERESTING_NUMBERS = {
    16: [0, 1, 2, 0x1234, 0x7FFF, 0x8000, 0xFFFE, 0xFFFF],
    32: [0, 1, 0xFFFF, 0x10000, 0x12345678, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF],
}


# ---- Reference results: (result, (N, Z, V, C)) -------------------------------

def reference_add(first, second, bit_count):
    result = (first + second) & ((1 << bit_count) - 1)
    true_sum = signed(first, bit_count) + signed(second, bit_count)
    overflow = int(true_sum != signed(result, bit_count))
    carry = int(first + second >= 1 << bit_count)
    return result, negative_and_zero(result, bit_count) + (overflow, carry)


def reference_subtract(first, second, bit_count):
    result = (first - second) & ((1 << bit_count) - 1)
    true_difference = signed(first, bit_count) - signed(second, bit_count)
    overflow = int(true_difference != signed(result, bit_count))
    no_borrow = int(first >= second)
    return result, negative_and_zero(result, bit_count) + (overflow, no_borrow)


def reference_multiply(first, second, bit_count):
    mask = (1 << bit_count) - 1
    result = (first * second) & mask
    true_product = signed(first, bit_count) * signed(second, bit_count)
    overflow = int(true_product != signed(result, bit_count))
    carry = int(first * second > mask)
    return result, negative_and_zero(result, bit_count) + (overflow, carry)


def reference_divide(dividend, divisor, bit_count, want_remainder):
    """Signed, truncating toward zero; DIVIDE_BY_ZERO for a zero divisor."""
    if divisor == 0:
        return DIVIDE_BY_ZERO
    numerator, denominator = signed(dividend, bit_count), signed(divisor, bit_count)
    quotient = abs(numerator) // abs(denominator)
    if (numerator < 0) != (denominator < 0):
        quotient = -quotient
    remainder = numerator - quotient * denominator
    answer = remainder if want_remainder else quotient
    result = answer & ((1 << bit_count) - 1)
    overflow = int(answer != signed(result, bit_count))
    return result, negative_and_zero(result, bit_count) + (overflow, 0)


def reference_arithmetic_shift(number, amount, bit_count):
    """
    Shift one bit at a time: left fills with 0 and sets V whenever the sign bit
    changes; right fills with the sign bit. C is the last bit shifted out.
    """
    mask = (1 << bit_count) - 1
    sign_bit = 1 << (bit_count - 1)
    overflow = 0
    carry = 0
    steps = min(abs(amount), bit_count + 1)  # past the width nothing changes any more
    for _ in range(steps):
        if amount > 0:
            carry = int(number & sign_bit != 0)
            shifted = (number << 1) & mask
            if (shifted & sign_bit) != (number & sign_bit):
                overflow = 1
        else:
            carry = number & 1
            shifted = (number >> 1) | (number & sign_bit)
        number = shifted
    return number, negative_and_zero(number, bit_count) + (overflow, carry)


def reference_logical_shift(number, amount, bit_count):
    """Shift one bit at a time, filling with 0 both ways. V is cleared; C is the last bit shifted out."""
    mask = (1 << bit_count) - 1
    carry = 0
    for _ in range(min(abs(amount), bit_count + 1)):
        if amount > 0:
            carry = number >> (bit_count - 1)
            number = (number << 1) & mask
        else:
            carry = number & 1
            number >>= 1
    return number, negative_and_zero(number, bit_count) + (0, carry)


def reference_rotate(number, amount, bit_count):
    """Rotate one bit at a time; C is the last bit rotated out, V is cleared."""
    mask = (1 << bit_count) - 1
    steps = abs(amount) % bit_count
    if steps == 0 and amount != 0:
        steps = bit_count  # a whole turn still moves every bit through C
    carry = 0
    for _ in range(steps):
        if amount > 0:
            carry = number >> (bit_count - 1)
            number = ((number << 1) & mask) | carry
        else:
            carry = number & 1
            number = (number >> 1) | (carry << (bit_count - 1))
    return number, negative_and_zero(number, bit_count) + (0, carry)


def reference_rotate_through_carry(number, carry, amount, bit_count):
    """Rotate the value and C together one bit at a time; V is cleared."""
    for _ in range(abs(amount) % (bit_count + 1)):
        if amount > 0:
            carry, number = number >> (bit_count - 1), ((number << 1) & ((1 << bit_count) - 1)) | carry
        else:
            carry, number = number & 1, (number >> 1) | (carry << (bit_count - 1))
    return number, negative_and_zero(number, bit_count) + (0, carry)


def reference_logic(result, bit_count):
    return result, negative_and_zero(result, bit_count) + (0, 0)


# ---- Building the cases ------------------------------------------------------

class Case:
    def __init__(self, name, commands, expected_stack, expected_flags, expected_trap):
        self.name = name
        self.commands = commands
        self.expected_stack = expected_stack
        self.expected_flags = expected_flags
        self.expected_trap = expected_trap  # a trap number, or None


def pushed_operands_case(name, operands, opcode, results, flags=FLAGS_UNCHANGED, starting_psw=STARTING_PSW):
    """
    Push the marker and the operands, run `opcode`, and expect `results` on
    the marker, or a trap (TYPE_ERROR, DIVIDE_BY_ZERO) that changes nothing.
    """
    stack_before = stack_image([MARKER] + operands)
    expected_trap = None
    if isinstance(results, str):
        expected_trap = TRAP_FOR_OUTCOME[results]
        expected_stack = stack_before
    else:
        expected_stack = stack_image([MARKER] + results)

    program = MARKER.push_syllables()
    for operand in operands:
        program += operand.push_syllables()
    program += [opcode, OPCODE_HALT]

    commands = ["reset"] + deposit_syllables(PROGRAM_ADDRESS, program)
    commands += [f"d psw 0x{starting_psw:04X}", f"go 0x{PROGRAM_ADDRESS:X}"]
    return Case(name, commands, expected_stack, flags, expected_trap)


def memory_stack_case(name, stack, opcode):
    """Lay out `stack` (lowest address first) in memory, run `opcode`, expect a type error."""
    base = STACK_END - len(stack)
    commands = ["reset"] + deposit_memory_image(base, stack)
    commands += deposit_syllables(PROGRAM_ADDRESS, [opcode, OPCODE_HALT])
    commands += [f"d sp 0x{base:X}", f"d psw 0x{STARTING_PSW:04X}", f"go 0x{PROGRAM_ADDRESS:X}"]
    return Case(name, commands, stack, FLAGS_UNCHANGED, TRAP_TYPE_ERROR)


def integer_cases():
    cases = []
    for bit_count in (16, 32):
        mask = (1 << bit_count) - 1
        for number in INTERESTING_NUMBERS[bit_count]:
            operand = integer(number, bit_count)
            label = f"{number:X}/{bit_count}"
            one_operand = [
                ("INC", OPCODE_INCREMENT, reference_add(number, 1, bit_count)),
                ("DEC", OPCODE_DECREMENT, reference_subtract(number, 1, bit_count)),
                ("COM", OPCODE_COMPLEMENT, reference_logic(~number & mask, bit_count)),
                ("NEG", OPCODE_NEGATE, reference_subtract(0, number, bit_count)),
            ]
            for mnemonic, opcode, (result, flags) in one_operand:
                cases.append(pushed_operands_case(f"{mnemonic} {label}", [operand], opcode,
                                                  [integer(result, bit_count)], flags))
            cases.append(pushed_operands_case(f"TST {label}", [operand], OPCODE_TEST, [],
                                              negative_and_zero(number, bit_count) + (0, 0)))

            # Two operands: the source may be narrower than the destination.
            source_widths = (16,) if bit_count == 16 else (16, 32)
            for source_bits in source_widths:
                for source_number in INTERESTING_NUMBERS[source_bits]:
                    source = integer(source_number, source_bits)
                    extended = sign_extend(source_number, source_bits, bit_count)
                    pair_label = f"{number:X},{source_number:X}/{bit_count},{source_bits}"
                    two_operand = [
                        ("ADD", OPCODE_ADD, reference_add(number, extended, bit_count)),
                        ("SUB", OPCODE_SUBTRACT, reference_subtract(number, extended, bit_count)),
                        ("AND", OPCODE_AND, reference_logic(number & extended, bit_count)),
                        ("OR", OPCODE_OR, reference_logic(number | extended, bit_count)),
                        ("XOR", OPCODE_XOR, reference_logic(number ^ extended, bit_count)),
                        ("MUL", OPCODE_MULTIPLY, reference_multiply(number, extended, bit_count)),
                        ("DIV", OPCODE_DIVIDE, reference_divide(number, extended, bit_count, False)),
                        ("RMD", OPCODE_REMAINDER, reference_divide(number, extended, bit_count, True)),
                    ]
                    for mnemonic, opcode, outcome in two_operand:
                        name = f"{mnemonic} {pair_label}"
                        if outcome == DIVIDE_BY_ZERO:
                            cases.append(pushed_operands_case(name, [operand, source], opcode, DIVIDE_BY_ZERO))
                            continue
                        result, flags = outcome
                        cases.append(pushed_operands_case(name, [operand, source], opcode,
                                                          [integer(result, bit_count)], flags))
                    compare_flags = reference_subtract(number, extended, bit_count)[1]
                    cases.append(pushed_operands_case(f"CMP {pair_label}", [operand, source], OPCODE_COMPARE,
                                                      [], compare_flags))
    return cases


def shift_cases():
    values = {16: [0, 1, 0x4000, 0x7FFF, 0x8000, 0xC000, 0xFFFF, 0x1234],
              32: [0, 1, 0x40000000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x12345678, 0xFFFF8000]}
    amounts = [(0, 16), (1, 16), (2, 16), (15, 16), (16, 16), (17, 16), (31, 16), (32, 16), (0x7FFF, 16),
               (0xFFFF, 16), (0xFFFE, 16), (0xFFF1, 16), (0xFFF0, 16), (0xFFEF, 16), (0x8000, 16),
               (33, 32), (0xFFFFFFE0, 32), (0x7FFFFFFF, 32), (0x80000000, 32), (0x10000, 32)]
    cases = []
    for bit_count in (16, 32):
        for number in values[bit_count]:
            for amount, amount_bits in amounts:
                signed_amount = signed(amount, amount_bits)
                operands = [integer(number, bit_count), integer(amount, amount_bits)]
                shifts = [("ASHL", OPCODE_ARITHMETIC_SHIFT, reference_arithmetic_shift),
                          ("LSHL", OPCODE_LOGICAL_SHIFT, reference_logical_shift),
                          ("ROTL", OPCODE_ROTATE, reference_rotate)]
                for mnemonic, opcode, reference in shifts:
                    result, flags = reference(number, signed_amount, bit_count)
                    name = f"{mnemonic} {number:X}/{bit_count} by {signed_amount}/{amount_bits}"
                    cases.append(pushed_operands_case(name, operands, opcode, [integer(result, bit_count)], flags))
                # Rotate through carry, starting with C clear and with C set (N, Z and V set
                # too: they must be replaced).
                for carry_in in (0, 1):
                    result, flags = reference_rotate_through_carry(number, carry_in, signed_amount, bit_count)
                    name = f"ROTLC {number:X}/{bit_count} by {signed_amount}/{amount_bits} C={carry_in}"
                    cases.append(pushed_operands_case(name, operands, OPCODE_ROTATE_THROUGH_CARRY,
                                                      [integer(result, bit_count)], flags,
                                                      PSW_SUPERVISOR | 0b1110 | carry_in))
    # Integers only, for both the value and the amount.
    for mnemonic, opcode in (("ASHL", OPCODE_ARITHMETIC_SHIFT), ("LSHL", OPCODE_LOGICAL_SHIFT), ("ROTL", OPCODE_ROTATE),
                             ("ROTLC", OPCODE_ROTATE_THROUGH_CARRY)):
        cases.append(pushed_operands_case(f"{mnemonic} float value", [float32(1.0), word(1)], opcode, TYPE_ERROR))
        cases.append(pushed_operands_case(f"{mnemonic} float amount", [word(1), float32(1.0)], opcode, TYPE_ERROR))
    return cases


def stack_operation_cases():
    small, middle, large = word(5), float64(1.5), double_word(0x12345678)
    return [
        pushed_operands_case("CPY", [middle], OPCODE_COPY, [middle, middle]),
        pushed_operands_case("DLT", [small, middle], OPCODE_DELETE, [small]),
        pushed_operands_case("CPYP", [small, middle], OPCODE_COPY_PAIR, [small, middle, small, middle]),
        pushed_operands_case("DLTP", [large, small, middle], OPCODE_DELETE_PAIR, [large]),
        pushed_operands_case("SWP", [small, middle], OPCODE_SWAP, [middle, small]),
    ]


def float_cases():
    cases = []
    for make_float in (float32, float64):
        for number in (0.0, 1.0, -1.0, 2.5, -2.5):
            operand = make_float(number)
            one_operand = [
                ("INC", OPCODE_INCREMENT, number + 1),
                ("DEC", OPCODE_DECREMENT, number - 1),
                ("COM", OPCODE_COMPLEMENT, -number - 1),
                ("NEG", OPCODE_NEGATE, -number),
            ]
            for mnemonic, opcode, result in one_operand:
                cases.append(pushed_operands_case(f"float {mnemonic} {number}", [operand], opcode,
                                                  [make_float(result)], float_flags(result) + (0, 0)))

    one = float80(1.0)
    cases += [
        pushed_operands_case("float80 INC 1", [one], OPCODE_INCREMENT, [float80(2.0)], (0, 0, 0, 0)),
        pushed_operands_case("float80 COM 1", [one], OPCODE_COMPLEMENT, [float80(-2.0)], (1, 0, 0, 0)),
        pushed_operands_case("float80 NEG 1", [one], OPCODE_NEGATE, [float80(-1.0)], (1, 0, 0, 0)),
        # NEG only flips the sign, even of a signalling NaN, and raises nothing.
        pushed_operands_case("NEG signalling NaN", [float32_from_bits(0x7FA00000)], OPCODE_NEGATE,
                             [float32_from_bits(0xFFA00000)], (0, 0, 0, 0)),
        # A narrower source is promoted to the destination's type.
        pushed_operands_case("float ADD", [float64(1.0), float32(0.5)], OPCODE_ADD, [float64(1.5)], (0, 0, 0, 0)),
        pushed_operands_case("float SUB", [float64(1.0), float32(3.0)], OPCODE_SUBTRACT, [float64(-2.0)], (1, 0, 0, 0)),
        pushed_operands_case("float MUL", [float64(1.5), float32(-2.0)], OPCODE_MULTIPLY, [float64(-3.0)], (1, 0, 0, 0)),
        pushed_operands_case("float MUL to -0", [float32(0.0), float32(-2.0)], OPCODE_MULTIPLY, [float32(-0.0)], (1, 1, 0, 0)),
        pushed_operands_case("float80 MUL", [float80(2.0), float80(2.0)], OPCODE_MULTIPLY, [float80(4.0)], (0, 0, 0, 0)),
        # DIV rounds as MCR says; RMD is the IEEE remainder (quotient to nearest, ties to even).
        pushed_operands_case("float DIV", [float64(7.0), float32(2.0)], OPCODE_DIVIDE, [float64(3.5)], (0, 0, 0, 0)),
        pushed_operands_case("float32 DIV rounds", [float32(1.0), float32(3.0)], OPCODE_DIVIDE,
                             [float32(1.0 / 3.0)], (0, 0, 0, 0)),
        pushed_operands_case("float80 DIV", [float80(-1.0), float80(4.0)], OPCODE_DIVIDE, [float80(-0.25)], (1, 0, 0, 0)),
        pushed_operands_case("float DIV by zero", [float64(-1.0), float64(0.0)], OPCODE_DIVIDE,
                             [float64(-math.inf)], (1, 0, 0, 0)),
        pushed_operands_case("float RMD 7 by 2", [float64(7.0), float64(2.0)], OPCODE_REMAINDER, [float64(-1.0)], (1, 0, 0, 0)),
        pushed_operands_case("float RMD 5 by 2", [float64(5.0), float64(2.0)], OPCODE_REMAINDER, [float64(1.0)], (0, 0, 0, 0)),
        pushed_operands_case("float RMD -5.5 by 2", [float32(-5.5), float32(2.0)], OPCODE_REMAINDER,
                             [float32(0.5)], (0, 0, 0, 0)),
        pushed_operands_case("float80 RMD 10 by 3", [float80(10.0), float80(3.0)], OPCODE_REMAINDER, [float80(1.0)], (0, 0, 0, 0)),
        pushed_operands_case("float RMD by zero", [float64(1.0), float64(0.0)], OPCODE_REMAINDER,
                             [float64_from_bits(0xFFF8000000000000)], (0, 0, 0, 0)),
        pushed_operands_case("float CMP", [float32(1.0), float32(3.0)], OPCODE_COMPARE, [], (1, 0, 0, 0)),
        pushed_operands_case("float TST", [float32(-1.0)], OPCODE_TEST, [], (1, 0, 0, 0)),
        # A word source is sign-extended before multiplying.
        pushed_operands_case("MUL sign-extended word", [double_word(0x10000), word(0xFFFF)], OPCODE_MULTIPLY,
                             [double_word(0xFFFF0000)], (1, 0, 0, 1)),
    ]
    return cases


def type_error_cases():
    a_word, a_float, a_double_word = word(5), float32(1.0), double_word(0x12345678)
    cases = []
    for opcode in (OPCODE_AND, OPCODE_OR, OPCODE_XOR):
        cases.append(pushed_operands_case(f"logic on floats {opcode:X}", [a_float, a_float], opcode, TYPE_ERROR))
    for opcode in (OPCODE_AND, OPCODE_OR, OPCODE_XOR, OPCODE_MULTIPLY, OPCODE_DIVIDE, OPCODE_REMAINDER):
        cases.append(pushed_operands_case(f"integer and float {opcode:X}", [a_word, a_float], opcode, TYPE_ERROR))
        cases.append(pushed_operands_case(f"narrowing {opcode:X}", [a_word, a_double_word], opcode, TYPE_ERROR))

    # Activation and interrupt records may only be handled by calls and returns.
    activation_record = [(0x200, TAG_ACTIVATION_RECORD)] + [(0, TAG_CONTINUATION)] * 2
    interrupt_record = [(0x200, TAG_INTERRUPT_RECORD)] + [(0, TAG_CONTINUATION)] * 5
    record_opcodes = [OPCODE_COPY, OPCODE_DELETE, OPCODE_INCREMENT, OPCODE_DECREMENT, OPCODE_COMPLEMENT,
                      OPCODE_NEGATE, OPCODE_TEST, OPCODE_COPY_PAIR, OPCODE_DELETE_PAIR, OPCODE_SWAP,
                      OPCODE_MULTIPLY, OPCODE_DIVIDE, OPCODE_REMAINDER, OPCODE_ARITHMETIC_SHIFT,
                      OPCODE_LOGICAL_SHIFT, OPCODE_ROTATE,
                      OPCODE_ROTATE_THROUGH_CARRY]
    pair_opcodes = (OPCODE_COPY_PAIR, OPCODE_DELETE_PAIR, OPCODE_SWAP, OPCODE_MULTIPLY, OPCODE_DIVIDE,
                    OPCODE_REMAINDER, OPCODE_ARITHMETIC_SHIFT, OPCODE_LOGICAL_SHIFT,
                    OPCODE_ROTATE, OPCODE_ROTATE_THROUGH_CARRY)
    for record_name, record in (("activation", activation_record), ("interrupt", interrupt_record)):
        for opcode in record_opcodes:
            cases.append(memory_stack_case(f"{record_name} record on top, {opcode:X}",
                                           record + MARKER.memory_image(), opcode))
            if opcode in pair_opcodes:
                cases.append(memory_stack_case(f"{record_name} record second, {opcode:X}",
                                               word(9).memory_image() + record + MARKER.memory_image(), opcode))
    return cases


def main():
    binary = binary_from_arguments()
    cases = integer_cases() + shift_cases() + stack_operation_cases() + float_cases() + type_error_cases()

    # Examine the PSW, SP and every word from the expected SP to the end of memory.
    command_lists = []
    for case in cases:
        expected_stack_pointer = STACK_END - len(case.expected_stack)
        command_lists.append(case.commands + [f"e psw sp 0x{expected_stack_pointer:X}-0xFFFF"])
    results = run_cases(binary, command_lists)

    report = Report("operations")
    for case, result in zip(cases, results):
        stack_pointer = result.registers["sp"]
        if stack_pointer == 0:
            stack_pointer = STACK_END  # an empty stack
        stack = result.words(STACK_END - len(case.expected_stack), STACK_END - 1)
        expected_trap = case.expected_trap
        passed = (stack == case.expected_stack
                  and stack_pointer == STACK_END - len(case.expected_stack)
                  and result.flags() == tuple(case.expected_flags)
                  and result.trap == expected_trap)
        report.check(case.name, passed,
                     f"got {describe_image(stack)} sp {stack_pointer:04X} flags {result.flags()} trap {result.trap}; "
                     f"want {describe_image(case.expected_stack)} flags {case.expected_flags} trap {expected_trap}")
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
