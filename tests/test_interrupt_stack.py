"""
Tests for traps, interrupts and privileged calls on the interrupt stack.

Every scenario starts from the same set-up: a call gate table at page 40
(word address 4000), the interrupt stack at ISSEL:ISP = 02:0000, the user
stack at 00:0000 with FP = 1234, and handlers in segment 01. Each checks
where CPU 0 stopped, registers, and the words on the stacks, including
the interrupt record:

    word 0  PC          word 3  old SP
    word 1  FP          word 4  old SSEL
    word 2  control     word 5  PSW
            (CB bit 7, CSEL bits 8-15)

A sweep also runs every opcode on operands that make most of them trap, and
checks that a handled trap does nothing but enter the handler.
"""

from acr200 import *

GATE_TABLE_PAGE = 0x40
GATE_TABLE_ADDRESS = GATE_TABLE_PAGE * 0x100
PRIVILEGED_GATE_BASE = 2048
GATE_PRESENT = 0x0200   # bit 6 of word 1
GATE_CALLABLE = 0x0100  # bit 7 of word 1
HANDLER_SEGMENT = 1
INTERRUPT_STACK_SEGMENT = 2
USER_FRAME_POINTER = 0x1234

CLOCK_VECTOR = 0x44
SYSTEM_CALL_GATE = 0x20  # gate 2080, as in the system call example in docs/ARCHITECTURE.md
CLOCK_LEVEL = 6
CLOCK_CONTROL_ADDRESS = 0xFF010
CLOCK_RELOAD_ADDRESS = 0xFF011

OPCODE_ILLEGAL = 0x48
OPCODE_BRANCH = 0x50
OPCODE_BRANCH_IF_EQUAL = 0x52
OPCODE_RETURN = 0x40
OPCODE_RETURN_AND_DELETE = 0x41
OPCODE_TEST = 0x86
OPCODE_INCREMENT = 0x82
OPCODE_COPY = 0x80
OPCODE_DELETE = 0x81
OPCODE_ADD = 0x8A
OPCODE_COMPARE = 0x8F
OPCODE_DIVIDE = 0x92
OPCODE_STORE_VIA_POINTER = 0x03
OPCODE_LOAD_WORD_VIA_POINTER = 0x18       # LD mode 3, type word
OPCODE_LOAD_DOUBLE_WORD_FROM_FRAME = 0x21 # LD mode 4, type double word
OPCODE_LOAD_ZERO_WORD = 0xD0
OPCODE_LOAD_CONSTANT_DOUBLE_WORD = 0xC1
OPCODE_SPLIT_RECORD = 0xC5
OPCODE_MAKE_INTERRUPT_RECORD = 0xC7


def callf(gate):
    """CALLF imm12: F0-FF with the gate number's top 4 bits, then the low 8."""
    return [0xF0 | (gate >> 8), gate & 0xFF]


def gate_commands(number, handler_pc, callable_gate=False):
    """Fill privileged gate 2048 + number with a present gate into segment 01."""
    address = GATE_TABLE_ADDRESS + 2 * (PRIVILEGED_GATE_BASE + number)
    control = GATE_PRESENT | HANDLER_SEGMENT
    if callable_gate:
        control |= GATE_CALLABLE
    return [f"d 0x{address:X} 0x{handler_pc:04X}", f"d 0x{address + 1:X} 0x{control:04X}"]


def handler_address(pc):
    return (HANDLER_SEGMENT << 16) | pc


def common_setup():
    commands = ["reset", f"d cgtr 0x{GATE_TABLE_PAGE:X}", f"d issel {INTERRUPT_STACK_SEGMENT}", "d isp 0",
                "d sp 0", f"d fp 0x{USER_FRAME_POINTER:X}"]
    commands += gate_commands(TRAP_ILLEGAL_INSTRUCTION, 0x0300)
    commands += gate_commands(TRAP_TYPE_ERROR, 0x0310)
    commands += gate_commands(9, 0x0330)                      # call gate not present or not callable
    commands += gate_commands(10, 0x0320, callable_gate=True)  # also a software trap: CALLF 2058
    commands += gate_commands(SYSTEM_CALL_GATE, 0x0400, callable_gate=True)  # a system call: CALLF 2080
    commands += gate_commands(CLOCK_VECTOR, 0x0500)           # an interrupt gate, not callable
    commands += gate_commands(TRAP_DIVIDE_BY_ZERO, 0x0340)
    commands += deposit_syllables(handler_address(0x0340), [OPCODE_HALT])
    commands += deposit_syllables(handler_address(0x0310), [OPCODE_HALT])
    commands += deposit_syllables(handler_address(0x0330), [OPCODE_HALT])
    return commands


def interrupt_record(pc, frame_pointer, control, old_sp, old_ssel, psw):
    return [(pc, TAG_INTERRUPT_RECORD), (frame_pointer, TAG_CONTINUATION), (control, TAG_CONTINUATION),
            (old_sp, TAG_CONTINUATION), (old_ssel, TAG_CONTINUATION), (psw, TAG_CONTINUATION)]


def interrupt_stack(address):
    return (INTERRUPT_STACK_SEGMENT << 16) | address


class Scenario:
    def __init__(self, name, commands, stopped_at, registers, memory=None, double_fault=False):
        self.name = name
        self.commands = common_setup() + commands
        self.stopped_at = stopped_at
        self.registers = registers
        self.memory = memory or {}  # first address -> list of (word, tag)
        self.double_fault = double_fault

    def all_commands(self):
        examine = ["e " + " ".join(self.registers)]
        for first_address, image in self.memory.items():
            examine.append(f"e 0x{first_address:X}-0x{first_address + len(image) - 1:X}")
        return self.commands + examine


def scenarios():
    result = []

    # A trap from user mode switches to the interrupt stack. User code: LDCW 1234, then an
    # illegal instruction at 00:0101.1. The handler halts.
    result.append(Scenario(
        "trap from user mode",
        deposit_syllables(PROGRAM_ADDRESS, word(0x1234).push_syllables() + [OPCODE_ILLEGAL])
        + deposit_syllables(handler_address(0x0300), [OPCODE_HALT])
        + ["d psw 0x0009", f"go 0x{PROGRAM_ADDRESS:X}"],
        stopped_at="01:0300.1",
        registers={"ssel": 2, "sp": 0xFFF8, "fp": 0xFFF8, "psw": 0x0199},
        memory={
            interrupt_stack(0xFFF8): interrupt_record(0x0101, USER_FRAME_POINTER, 0x0100, 0xFFFF, 0, 0x0019)
            + double_word(0x000101).memory_image(),  # the faulting address
            0xFFFF: word(0x1234).memory_image(),     # the user stack is untouched
        }))

    # A software trap (CALLF 2058) runs LDCW 0; TST (setting Z) and returns: RET restores
    # the PSW and the user stack, discarding the information.
    software_trap = (deposit_syllables(PROGRAM_ADDRESS, callf(PRIVILEGED_GATE_BASE + 10) + [OPCODE_HALT])
                     + deposit_syllables(handler_address(0x0320), word(0).push_syllables() + [OPCODE_TEST, OPCODE_RETURN])
                     + ["d psw 0x0009", f"d pc 0x{PROGRAM_ADDRESS:X}"])
    result.append(Scenario(
        "software trap, inside the handler",
        software_trap + ["step 3"],
        stopped_at="01:0322.0",
        registers={"ssel": 2, "sp": 0xFFFA, "psw": 0x0184}))
    result.append(Scenario(
        "software trap, after RET",
        software_trap + ["step 4"],
        stopped_at="00:0101.0",
        registers={"ssel": 0, "sp": 0, "fp": USER_FRAME_POINTER, "psw": 0x0009, "pc": 0x0101, "cb": 0}))

    # The trap 6 handler replaces the return PC in its own interrupt record (the example in
    # docs/ARCHITECTURE.md): SPLTR; DLT; LDCW 0200; MKIR; RET.
    result.append(Scenario(
        "handler edits its interrupt record",
        deposit_syllables(PROGRAM_ADDRESS, [OPCODE_ILLEGAL])
        + deposit_syllables(handler_address(0x0300),
                            [OPCODE_SPLIT_RECORD, OPCODE_DELETE] + word(0x0200).push_syllables()
                            + [OPCODE_MAKE_INTERRUPT_RECORD, OPCODE_RETURN])
        + ["d psw 0x0009", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 6"],
        stopped_at="00:0200.0",
        registers={"ssel": 0, "sp": 0, "fp": USER_FRAME_POINTER, "psw": 0x0009}))

    # A system call (CALLF 2080) with one argument, 5, returning 6 in the slot the caller
    # reserved. The handler finds the caller's stack through the record's old SSEL:SP:
    #   LDL FP+3; LDW via pointer (the argument); INC;
    #   LDL FP+3; LDCW 1; ADD (pointer to the result slot); ST via pointer; RETDL 0
    old_stack_pointer = [OPCODE_LOAD_DOUBLE_WORD_FROM_FRAME, 3]
    system_call_handler = (old_stack_pointer + [OPCODE_LOAD_WORD_VIA_POINTER, OPCODE_INCREMENT]
                           + old_stack_pointer + word(1).push_syllables()
                           + [OPCODE_ADD, OPCODE_STORE_VIA_POINTER, OPCODE_RETURN_AND_DELETE, 0])
    result.append(Scenario(
        "system call with an argument and a result",
        deposit_syllables(PROGRAM_ADDRESS, [OPCODE_LOAD_ZERO_WORD] + word(5).push_syllables()
                          + callf(PRIVILEGED_GATE_BASE + SYSTEM_CALL_GATE) + [OPCODE_HALT])
        + deposit_syllables(handler_address(0x0400), system_call_handler)
        + ["d psw 0", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 11"],
        stopped_at="00:0103.0",
        registers={"ssel": 0, "sp": 0xFFFF, "fp": USER_FRAME_POINTER, "psw": 0},
        memory={0xFFFF: word(6).memory_image()}))

    # The trap 6 handler runs TST on its own record, a type error: the nested trap stays on
    # the interrupt stack, and its information is the record's address.
    result.append(Scenario(
        "nested trap stays on the interrupt stack",
        deposit_syllables(PROGRAM_ADDRESS, [OPCODE_ILLEGAL])
        + deposit_syllables(handler_address(0x0300), [OPCODE_TEST])
        + ["d psw 0", f"go 0x{PROGRAM_ADDRESS:X}"],
        stopped_at="01:0310.1",
        registers={"ssel": 2, "sp": 0xFFF0, "fp": 0xFFF0, "psw": 0x0190},
        memory={interrupt_stack(0xFFF0):
                interrupt_record(0x0300, 0xFFF8, 0x0001, 0xFFF8, 2, 0x0180)
                + double_word(interrupt_stack(0xFFF8)).memory_image()
                + interrupt_record(0x0100, USER_FRAME_POINTER, 0, 0, 0, 0)
                + double_word(0x000100).memory_image()}))

    # Clock interrupts (level 6, vector 44) while user code loops. The handler clears the
    # tick, counts interrupts in 00:0080, returns, and halts on the fifth.
    counter = double_word(0x80).words
    clock_handler = (word(0xE000).push_syllables()                                   # clear TICK in the CSR
                     + double_word(CLOCK_CONTROL_ADDRESS).push_syllables() + [OPCODE_STORE_VIA_POINTER]
                     + load_constant(TAG_DOUBLE_WORD, counter) + [OPCODE_LOAD_WORD_VIA_POINTER]
                     + [OPCODE_INCREMENT, OPCODE_COPY]                               # count + 1, twice
                     + load_constant(TAG_DOUBLE_WORD, counter) + [OPCODE_STORE_VIA_POINTER]
                     + word(5).push_syllables() + [OPCODE_COMPARE, OPCODE_BRANCH_IF_EQUAL, 1,
                                                   OPCODE_RETURN, OPCODE_HALT])
    user_loop_address = 0x2000
    result.append(Scenario(
        "hardware interrupts",
        # BR to itself: a single instruction, so every interrupt arrives at the same place.
        deposit_syllables(user_loop_address, [OPCODE_BRANCH] + encode_displacement(-2))
        + deposit_syllables(handler_address(0x0500), clock_handler)
        + ["d 0x80 0", f"d 0x{CLOCK_RELOAD_ADDRESS:X} 1000", f"d 0x{CLOCK_CONTROL_ADDRESS:X} 0xC000",
           "d psw 0x0049", f"go 0x{user_loop_address:X}"],
        stopped_at="01:050F.1",
        registers={"ssel": 2, "psw": (CLOCK_LEVEL << 12) | 0x01D5},
        memory={0x80: word(5).memory_image(),
                interrupt_stack(0xFFF8): interrupt_record(user_loop_address, USER_FRAME_POINTER, 0, 0, 0, 0x0049)
                + double_word((CLOCK_LEVEL << 16) | CLOCK_VECTOR).memory_image()}))

    # With the interrupt stack in missing memory, entering the handler double-faults, and
    # the CPU halts at the faulting instruction.
    result.append(Scenario(
        "double fault",
        deposit_syllables(PROGRAM_ADDRESS, [OPCODE_ILLEGAL])
        + ["set memory size=0x80000", "d issel 0x08", "d psw 0", f"go 0x{PROGRAM_ADDRESS:X}"],
        stopped_at="00:0100.0",
        registers={"sp": 0, "ssel": 0, "psw": 0},
        double_fault=True))

    # An integer divide by zero from user mode: LDCW 7; LDCW 0; DIV at 00:0101.0. The
    # information is the divisor's address, the user stack is left as it was.
    result.append(Scenario(
        "integer divide by zero",
        deposit_syllables(PROGRAM_ADDRESS, word(7).push_syllables() + word(0).push_syllables() + [OPCODE_DIVIDE])
        + ["d psw 0", f"go 0x{PROGRAM_ADDRESS:X}"],
        stopped_at="01:0340.1",
        registers={"ssel": 2, "sp": 0xFFF8},
        memory={interrupt_stack(0xFFF8): interrupt_record(0x0103, USER_FRAME_POINTER, 0, 0xFFFE, 0, 0)
                + double_word(0x00FFFE).memory_image(),
                0xFFFE: word(0).memory_image() + word(7).memory_image()}))

    # A user CALLF to the clock's interrupt gate (not callable) raises trap 9, reporting the
    # gate entry's address.
    clock_gate_address = GATE_TABLE_ADDRESS + 2 * (PRIVILEGED_GATE_BASE + CLOCK_VECTOR)
    result.append(Scenario(
        "calling an interrupt gate is refused",
        deposit_syllables(PROGRAM_ADDRESS, callf(PRIVILEGED_GATE_BASE + CLOCK_VECTOR))
        + ["d psw 0", f"go 0x{PROGRAM_ADDRESS:X}"],
        stopped_at="01:0330.1",
        registers={"ssel": 2, "sp": 0xFFF8},
        memory={interrupt_stack(0xFFF8): interrupt_record(0x0100, USER_FRAME_POINTER, 0, 0, 0, 0)
                + double_word(clock_gate_address).memory_image()}))
    return result


def check_every_opcode_enters_its_handler(binary, report):
    """
    Run each opcode with operands of wrong types, or a stack in missing memory, first with
    no handlers (a double fault names the trap) and then, if it trapped, with one for it.
    One step must then leave the CPU at the start of the handler, with the interrupt record
    holding the state from before the instruction.
    """
    reserved = Value(9, [0])
    stacks = {
        "a reserved type": [word(1), word(1), reserved],
        "a word and a float": [word(1), word(1), float32(1.0)],
        "a float and a word": [word(1), float32(1.0), word(1)],
        "a word and a large number": [word(1), word(1), double_word(0x10000)],
        "a missing stack": None,
    }
    psw = PSW_SUPERVISOR | PSW_FLAGS
    cases = []
    for stack_name, values in stacks.items():
        for opcode in range(256):
            image = stack_image(values) if values else []
            selector, pointer = (0, 0x9000 - len(image)) if values else (8, 0x9000)
            commands = ["reset", "set memory size=0x80000", f"d cgtr 0x{GATE_TABLE_PAGE:X}",
                        f"d issel {INTERRUPT_STACK_SEGMENT}", f"d ssel {selector}", f"d sp 0x{pointer:X}",
                        f"d fp 0x{USER_FRAME_POINTER:X}", "d isel 3", "d ix 0x4567"]
            commands += deposit_memory_image(pointer, image) + deposit_syllables(PROGRAM_ADDRESS, [opcode, 0, 0, 0])
            run = [f"d psw 0x{psw:X}", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 1", "e pc csel cb sp ssel fp psw isel ix",
                   f"e 0x{interrupt_stack(0xFFF8):X}-0x{interrupt_stack(0xFFFD):X}"]
            cases.append((f"{opcode:02X} on {stack_name}", opcode, selector, pointer, commands, run))

    unhandled = run_cases(binary, [commands + run for *_, commands, run in cases])
    trapping = [(case, result.trap) for case, result in zip(cases, unhandled) if result.trap is not None]
    handled = run_cases(binary, [commands + gate_commands(trap, 0x0300 + trap) + run
                                 for (*_, commands, run), trap in trapping])
    for ((name, _, selector, pointer, _, _), trap), result in zip(trapping, handled):
        got = {register: result.registers.get(register)
               for register in ("pc", "csel", "cb", "sp", "ssel", "fp", "psw", "isel", "ix")}
        want = {"pc": 0x0300 + trap, "csel": HANDLER_SEGMENT, "cb": 0, "sp": 0xFFF8, "ssel": INTERRUPT_STACK_SEGMENT,
                "fp": 0xFFF8, "psw": psw | 0x0100, "isel": 3, "ix": 0x4567}
        record = result.words(interrupt_stack(0xFFF8), interrupt_stack(0xFFFD))
        want_record = interrupt_record(PROGRAM_ADDRESS, USER_FRAME_POINTER, 0, pointer, selector, psw)
        report.check(f"trap {trap} handled, {name}", got == want and record == want_record and not result.double_fault,
                     f"{got}, record {describe_image(record)}")

    # The sweep is worth little if these did not trap: ST, LD, LDA, CALLS, JMP, MKCS, MKPS, MOVC, MOVCLA, MOVCLAP,
    # MOVCRA, MOVCRAP, FILL, GETC, PUTC, TAKE, DROP, SCAN, SEEK.
    type_errors = {case[1] for case, trap in trapping if trap == TRAP_TYPE_ERROR}
    report.check("instructions that must have trapped", {0x03, 0x18, 0x4B, 0x42, 0x43, 0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x6B, 0x6C, 0x6D} <= type_errors)


def main():
    binary = binary_from_arguments()
    all_scenarios = scenarios()
    results = run_cases(binary, [scenario.all_commands() for scenario in all_scenarios])

    report = Report("interrupt stack")
    for scenario, result in zip(all_scenarios, results):
        problems = []
        if result.stopped_at != scenario.stopped_at:
            problems.append(f"stopped at {result.stopped_at}, want {scenario.stopped_at}")
        for name, expected in scenario.registers.items():
            got = result.registers.get(name)
            if got != expected:
                problems.append(f"{name} {got if got is None else f'{got:04X}'}, want {expected:04X}")
        for first_address, expected_image in scenario.memory.items():
            got_image = result.words(first_address, first_address + len(expected_image) - 1)
            if got_image != expected_image:
                problems.append(f"memory at {first_address:05X} {describe_image(got_image)}, "
                                f"want {describe_image(expected_image)}")
        if result.double_fault != scenario.double_fault:
            problems.append(f"double fault {result.double_fault}, want {scenario.double_fault}")
        report.check(scenario.name, not problems, "; ".join(problems))
    check_every_opcode_enters_its_handler(binary, report)
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
