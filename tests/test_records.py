"""
Tests for SPLTR, MKR and MKIR (C5-C7), which convert between a call record on
top of the stack and its separate words.

Most cases deposit a stack, run one instruction, and check that the tags
changed as expected while the words, SP and the flags did not. A trap ends in
a double fault (no call gate table is set up) and must leave the stack as it
was.
"""

from acr200 import *

OPCODE_RETURN = 0x40
OPCODE_SPLIT_RECORD = 0xC5
OPCODE_MAKE_RECORD = 0xC6
OPCODE_MAKE_INTERRUPT_RECORD = 0xC7

TRAP_READ_ONLY = 4
TRAP_PRIVILEGED_INSTRUCTION = 7

PSW_VIRTUAL_MEMORY = 0x0020
SUPERVISOR = PSW_SUPERVISOR
USER = 0

# Every bit pattern is kept, including the reserved bits of the control words.
RECORD_WORDS = [0x1234, 0xFFF0, 0xFFFF, 0x8000, 0xABCD, 0x7F8F]
ACTIVATION_RECORD = Value(TAG_ACTIVATION_RECORD, RECORD_WORDS[:3])
INTERRUPT_RECORD = Value(TAG_INTERRUPT_RECORD, RECORD_WORDS)
BELOW = double_word(0xDEADBEEF)  # the item below the operand, never touched


def separate_words(numbers):
    """Words to push so that numbers[0] ends up on top."""
    return [word(number) for number in reversed(numbers)]


class Case:
    def __init__(self, name, opcode, before, after=None, trap=None, psw=SUPERVISOR,
                 stack_end=STACK_END, setup=()):
        """`before` and `after` are values in push order; `after` None means unchanged."""
        self.name = name
        self.before = stack_image(before)
        self.after = self.before if after is None else stack_image(after)
        self.trap = trap
        self.psw = psw
        self.stack_pointer = stack_end - len(self.before)
        self.commands = (["reset"] + deposit_memory_image(self.stack_pointer, self.before)
                         + deposit_syllables(PROGRAM_ADDRESS, [opcode]) + list(setup)
                         + [f"d sp 0x{self.stack_pointer:X}", f"d psw 0x{psw:X}", f"d pc 0x{PROGRAM_ADDRESS:X}",
                            "step 1", "e sp psw", "d psw 0x80",
                            f"e 0x{self.stack_pointer:X}-0x{stack_end - 1:X}"])

    def problems(self, result):
        found = []
        if result.trap != self.trap:
            found.append(f"trap {result.trap}, want {self.trap}")
        if result.registers.get("sp") != self.stack_pointer:
            found.append(f"sp {result.registers.get('sp')}, want {self.stack_pointer}")
        # After a trap the PSW is as it was; otherwise only CB (the next syllable) differs.
        expected_psw = self.psw if self.trap is not None else self.psw | 0x0010
        if result.registers.get("psw") != expected_psw:
            found.append(f"psw {result.registers.get('psw')}, want {expected_psw}")
        image = result.words(self.stack_pointer, self.stack_pointer + len(self.after) - 1)
        if image != self.after:
            found.append(f"stack {describe_image(image)}, want {describe_image(self.after)}")
        return found


def conversion_cases():
    cases = []
    for flags in (0, PSW_FLAGS):
        for mode in (SUPERVISOR, USER):
            psw = mode | flags
            three_words = separate_words(ACTIVATION_RECORD.words)
            six_words = separate_words(INTERRUPT_RECORD.words)
            cases += [
                Case(f"SPLTR activation record, psw {psw:02X}", OPCODE_SPLIT_RECORD,
                     [BELOW, ACTIVATION_RECORD], [BELOW] + three_words, psw=psw),
                Case(f"SPLTR interrupt record, psw {psw:02X}", OPCODE_SPLIT_RECORD,
                     [BELOW, INTERRUPT_RECORD], [BELOW] + six_words, psw=psw),
                Case(f"MKR, psw {psw:02X}", OPCODE_MAKE_RECORD,
                     [BELOW] + three_words, [BELOW, ACTIVATION_RECORD], psw=psw),
            ]
            if mode == SUPERVISOR:
                cases.append(Case(f"MKIR, psw {psw:02X}", OPCODE_MAKE_INTERRUPT_RECORD,
                                  [BELOW] + six_words, [BELOW, INTERRUPT_RECORD], psw=psw))
            else:
                cases.append(Case(f"MKIR, psw {psw:02X}", OPCODE_MAKE_INTERRUPT_RECORD,
                                  [BELOW] + six_words, trap=TRAP_PRIVILEGED_INSTRUCTION, psw=psw))
    # The privilege check comes before the type check.
    cases.append(Case("MKIR in user mode on a float", OPCODE_MAKE_INTERRUPT_RECORD, [float64(1.0)],
                      trap=TRAP_PRIVILEGED_INSTRUCTION, psw=USER))
    return cases


def type_error_cases():
    cases = []
    not_records = [word(1), double_word(1), float32(1.0), float64(1.0), float80(1.0),
                   Value(5, [0]), Value(6, [0]), Value(9, [0]), Value(TAG_CONTINUATION, [0])]
    for value in not_records:
        cases.append(Case(f"SPLTR on tag {value.tag}", OPCODE_SPLIT_RECORD, [BELOW, value], trap=TRAP_TYPE_ERROR))

    # One item that is not a word, at every depth among the words MKR and MKIR need.
    not_words = not_records[1:] + [ACTIVATION_RECORD, INTERRUPT_RECORD]
    for name, opcode, words_needed in (("MKR", OPCODE_MAKE_RECORD, 3),
                                       ("MKIR", OPCODE_MAKE_INTERRUPT_RECORD, 6)):
        for value in not_words:
            for depth in range(words_needed):
                stack = [value] + [word(number) for number in range(depth)]
                cases.append(Case(f"{name}, tag {value.tag} below {depth} words", opcode, stack,
                                  trap=TRAP_TYPE_ERROR))
    return cases


def fault_cases():
    """The operand straddles two pages and the second is read-only: nothing may be written."""
    page_directory = 0x50
    page_table = 0x51
    present = 0x8000
    read_only = 0x2000
    setup = [f"d 0x{page_directory << 8:X} 0x{present | page_table:X}", f"d pdp 0x{page_directory:X}",
             f"d 0x{(page_table << 8) + 0x01:X} 0x{present | 0x01:X}",               # the program
             f"d 0x{(page_table << 8) + 0x60:X} 0x{present | 0x60:X}",               # the top of the stack
             f"d 0x{(page_table << 8) + 0x61:X} 0x{present | read_only | 0x61:X}"]   # the rest of it
    cases = []
    for name, opcode, operand in (
            ("SPLTR", OPCODE_SPLIT_RECORD, [ACTIVATION_RECORD]),
            ("SPLTR", OPCODE_SPLIT_RECORD, [INTERRUPT_RECORD]),
            ("MKR", OPCODE_MAKE_RECORD, separate_words(ACTIVATION_RECORD.words)),
            ("MKIR", OPCODE_MAKE_INTERRUPT_RECORD, separate_words(INTERRUPT_RECORD.words))):
        cases.append(Case(f"{name} into a read-only page", opcode, operand, trap=TRAP_READ_ONLY,
                          psw=SUPERVISOR | PSW_VIRTUAL_MEMORY, stack_end=0x6101, setup=setup))
    return cases


def return_cases():
    """Build a record from pushed words, point FP at it and return through it."""
    cases = []
    for name, opcode, record_words, expected in (
            ("MKR then RET", OPCODE_MAKE_RECORD, [0x0200, 0x4321, 0x0103],
             {"pc": 0x0200, "csel": 3, "cb": 1, "fp": 0x4321, "sp": 0, "ssel": 0, "psw": 0x0090}),
            ("MKIR then RET", OPCODE_MAKE_INTERRUPT_RECORD, [0x0200, 0x4321, 0x0103, 0x8000, 5, 0x000A],
             {"pc": 0x0200, "csel": 3, "cb": 1, "fp": 0x4321, "sp": 0x8000, "ssel": 5, "psw": 0x001A})):
        syllables = []
        for value in separate_words(record_words):
            syllables += value.push_syllables()
        syllables += [opcode, OPCODE_RETURN]
        commands = (["reset"] + deposit_syllables(PROGRAM_ADDRESS, syllables)
                    + [f"d fp 0x{STACK_END - len(record_words):X}", f"d pc 0x{PROGRAM_ADDRESS:X}",
                       f"step {len(record_words) + 2}", "e " + " ".join(expected)])
        cases.append((name, commands, expected))
    return cases


def main():
    binary = binary_from_arguments()
    report = Report("records")

    cases = conversion_cases() + type_error_cases() + fault_cases()
    for case, result in zip(cases, run_cases(binary, [case.commands for case in cases])):
        problems = case.problems(result)
        report.check(case.name, not problems, "; ".join(problems))

    returns = return_cases()
    for (name, _, expected), result in zip(returns, run_cases(binary, [commands for _, commands, _ in returns])):
        got = {register: result.registers.get(register) for register in expected}
        report.check(name, got == expected, f"registers {got}, want {expected}")
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
