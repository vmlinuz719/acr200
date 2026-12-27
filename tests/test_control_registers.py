"""
Tests for the instructions that move control registers: POPMC, PSHMC, ORMC
and ANDMC (98-9B, unprivileged), POPSW, PSHSW, ORSW and ANDSW (9C-9F,
limited to the flags in user mode) and FLSHPG to PSHISPS (A7-AF, privileged), and for the state after reset.

Each single-instruction case checks every register the group can change, SP,
the flags, the next code address and the stack. The last cases are short
programs: rounding and exception masks, starting a user program from reset
as docs/ARCHITECTURE.md shows, holding off an interrupt, turning on paging,
switching page directories and what flushes the TLB.
"""

from acr200 import *

POPMC, PSHMC, ORMC, ANDMC = 0x98, 0x99, 0x9A, 0x9B
POPSW, PSHSW, ORSW, ANDSW = 0x9C, 0x9D, 0x9E, 0x9F
FLSHPG = 0xA7
POPPD, POPCGT, POPISP, POPISPS, PSHPD, PSHCGT, PSHISPL, PSHISPS = range(0xA8, 0xB0)
NAMES = {POPMC: "POPMC", PSHMC: "PSHMC", ORMC: "ORMC", ANDMC: "ANDMC",
         POPSW: "POPSW", PSHSW: "PSHSW", ORSW: "ORSW", ANDSW: "ANDSW", FLSHPG: "FLSHPG", POPPD: "POPPD", POPCGT: "POPCGT",
         POPISP: "POPISP", POPISPS: "POPISPS", PSHPD: "PSHPD", PSHCGT: "PSHCGT", PSHISPL: "PSHISPL",
         PSHISPS: "PSHISPS"}
PRIVILEGED = range(0xA7, 0xB0)
WITH_OPERAND = (POPMC, ORMC, ANDMC, POPSW, ORSW, ANDSW, FLSHPG, POPPD, POPCGT, POPISP, POPISPS)

MKIR, RET, CALLS, ADDSD, DIV, ILLEGAL = 0xC7, 0x40, 0x42, 0xA1, 0x92, 0x48
LOAD_WORD_VIA_POINTER, STORE_VIA_POINTER = 0x18, 0x03
AND, TST, BRANCH_IF_EQUAL = 0x8C, 0x86, 0x52

START = 0x8000
WINDOW = 8  # words examined on each side of the starting SP
OLD = {"mcr": 0x03E5, "pdr": 0x0ABC, "cgtr": 0x5678, "isp": 0x9ABC, "issel": 0xDE}
PSW_INTERRUPT_STACK = 0x0100
PSW_CODE_BYTE = 0x0010
USER_PSW = 0x5740  # user mode with priority 5, a reserved bit, IP, IST and EIE set
PSW_INTERRUPT_ENABLE = 0x0040
CLOCK_VECTOR = 0x44
CLOCK_CONTROL_ADDRESS = 0xFF010
CLOCK_TICK = 0x2000
PSW_VIRTUAL_MEMORY = 0x0020
TRAP_BUS_ERROR = 0
TRAP_PRIVILEGED = 7
PRESENT = 0x8000


def make_case(name, opcode, top=None, pushed=None, changes=None, trap=None, flags=PSW_FLAGS, psw=PSW_SUPERVISOR,
              start=START, old=OLD):
    """`top` is the value at the starting SP, `pushed` the one that should be pushed, `changes` the new registers."""
    addresses = [(start - WINDOW + offset) & 0xFFFF for offset in range(2 * WINDOW)]
    image = [(0x1100 + offset, TAG_FLOAT_32) for offset in range(2 * WINDOW)]
    expected_sp = start
    if top is not None:
        image[WINDOW:WINDOW + len(top.words)] = top.memory_image()
        if trap is None:
            expected_sp += len(top.words)
    commands = ["reset"]
    commands += [f"d 0x{address:X} 0x{value:04X} tag={tag}" for address, (value, tag) in zip(addresses, image)]
    commands += deposit_syllables(PROGRAM_ADDRESS, [opcode])
    if pushed is not None:
        expected_sp -= len(pushed.words)
        image[WINDOW - len(pushed.words):WINDOW] = pushed.memory_image()
    commands += [f"d {register} 0x{value:X}" for register, value in old.items()]
    # The gate table is empty, so a trap is a double fault and leaves the CPU as it was.
    commands += [f"d sp 0x{start:X}", f"d psw 0x{psw | flags:X}", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 1",
                 "e sp psw " + " ".join(old)]
    commands += [f"e 0x{address:X}" for address in addresses]
    want = {**old, "sp": expected_sp & 0xFFFF, "psw": psw | flags | (PSW_CODE_BYTE if trap is None else 0),
            **(changes or {})}
    location = syllable_location(0 if trap is not None else 1)

    def check(result):
        found = [f"{register} {result.registers[register]:04X}, want {value:04X}"
                 for register, value in want.items() if result.registers[register] != value]
        if result.trap != trap:
            found.append(f"trap {result.trap}, want {trap}")
        if result.stopped_at != location:
            found.append(f"stopped at {result.stopped_at}, want {location}")
        got = [result.memory.get(address) for address in addresses]
        if got != image:
            found.append(f"stack {describe_image(got)}, want {describe_image(image)}")
        return found

    return name, commands, check


def operand_for(opcode):
    return word(1) if opcode in WITH_OPERAND else None


def single_instruction_cases():
    found = []
    old_mcr = OLD["mcr"]
    for flags in (0, PSW_FLAGS):
        for start in (START, 0x0000, 0x0001, 0xFFFF):  # SP wraps within SSEL
            for psw in (PSW_SUPERVISOR, PSW_SUPERVISOR | PSW_INTERRUPT_STACK, 0, USER_PSW):
                options = {"flags": flags, "start": start, "psw": psw}
                where = f"at {start:X}, psw {psw | flags:X}"
                cases = []  # opcode, operand, pushed value, changed registers
                for number in (0, 0x0018, 0xFFF8, 0x1234, 0xFFFF):
                    cases += [(POPMC, word(number), None, {"mcr": number}),
                              (ORMC, word(number), None, {"mcr": old_mcr | number}),
                              (ANDMC, word(number), None, {"mcr": old_mcr & number})]
                cases.append((PSHMC, None, word(old_mcr), {}))
                # CB is 1 after the instruction, whatever the operand says. User mode has only the flags.
                old_psw = psw | flags | PSW_CODE_BYTE
                writable = 0xFFFF ^ PSW_CODE_BYTE if psw & PSW_SUPERVISOR else PSW_FLAGS
                for number in (0, 0x0080, 0x5181, 0xFFEF, 0x0010, 0xFFFF, 0x0006, 0xFFF5):
                    for opcode, result in ((POPSW, number), (ORSW, old_psw | number), (ANDSW, old_psw & number)):
                        cases.append((opcode, word(number), None,
                                      {"psw": result & writable | old_psw & ~writable}))
                cases.append((PSHSW, None, word(old_psw if psw & PSW_SUPERVISOR else flags), {}))
                if psw & PSW_SUPERVISOR:
                    for number in (0, 0x4321, 0x8000, 0xFFFF):
                        cases += [(POPPD, word(number), None, {"pdr": number & 0x0FFF}),
                                  (POPCGT, word(number), None, {"cgtr": number}),
                                  (POPISP, word(number), None, {"isp": number}),
                                  (POPISPS, word(number), None, {"issel": number & 0xFF})]
                    for number in (0, 0x00ABCDEF, 0xFFFFFFFF, 0x12345678):  # the top 8 bits are ignored
                        cases.append((POPISP, double_word(number), None,
                                      {"isp": number & 0xFFFF, "issel": number >> 16 & 0xFF}))
                    cases += [(FLSHPG, word(0x1234), None, {}), (FLSHPG, double_word(0xFFFFFFFF), None, {})]
                    cases += [(PSHPD, None, word(OLD["pdr"]), {}), (PSHCGT, None, word(OLD["cgtr"]), {}),
                              (PSHISPS, None, word(OLD["issel"]), {}),
                              (PSHISPL, None, double_word(OLD["issel"] << 16 | OLD["isp"]), {})]
                for opcode, top, pushed, changes in cases:
                    found.append(make_case(f"{NAMES[opcode]} {top or ''} {where}", opcode, top, pushed, changes,
                                           **options))

    wrong = [float32(1.0), float64(1.0), float80(1.0), Value(5, [0]), Value(6, [0, 0]),
             Value(TAG_ACTIVATION_RECORD, [0] * 3), Value(TAG_INTERRUPT_RECORD, [0] * 6), Value(9, [0]),
             Value(TAG_CONTINUATION, [0])]
    for opcode in NAMES:
        if operand_for(opcode) is None:
            continue
        for value in wrong + ([] if opcode in (POPISP, FLSHPG) else [double_word(1)]):
            found.append(make_case(f"{NAMES[opcode]} tag {value.tag}", opcode, value, trap=TRAP_TYPE_ERROR))
    for opcode in PRIVILEGED:
        found.append(make_case(f"{NAMES[opcode]} in user mode", opcode, operand_for(opcode), trap=TRAP_PRIVILEGED,
                               psw=0))
        # The privilege is checked before the operand.
        found.append(make_case(f"{NAMES[opcode]} in user mode, float operand", opcode, float32(1.0),
                               trap=TRAP_PRIVILEGED, psw=0))
    return found


def fault_case(opcode):
    """The stack is where there is no memory: a bus error that changes nothing."""
    commands = (["reset"] + deposit_syllables(PROGRAM_ADDRESS, [opcode])
                + [f"d {register} 0x{value:X}" for register, value in OLD.items()]
                + ["d ssel 0x0F", "d sp 0xF100", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 1", "e sp " + " ".join(OLD)])

    def check(result):
        want = {**OLD, "sp": 0xF100}
        return [] if result.trap == TRAP_BUS_ERROR and result.registers == want else [result.text]

    return f"{NAMES[opcode]} without stack memory", commands, check


def session_case(name, commands, registers, memory=None, trap=None, stopped_at=None):
    """Run commands, then compare registers and memory (first address -> image)."""
    memory = memory or {}
    commands = ["reset"] + commands + ["e " + " ".join(registers)]
    commands += [f"e 0x{address:X}-0x{address + len(image) - 1:X}" for address, image in memory.items()]

    def check(result):
        good = (result.registers == registers and result.trap == trap
                and all(result.words(address, address + len(image) - 1) == image for address, image in memory.items())
                and stopped_at in (None, result.stopped_at))
        return [] if good else [f"want {registers} {memory} trap {trap} at {stopped_at}", result.text]

    return name, commands, check


def push(*values):
    return [syllable for value in values for syllable in value.push_syllables()]


def program_cases():
    cases = [session_case("reset state", [], {"psw": 0x0180, "mcr": 0x03E0, "pdr": 0, "cgtr": 0, "isp": 0, "issel": 0,
                                              "ssel": 0, "sp": 0, "fp": 0, "csel": 0, "pc": 0})]

    # A trap straight after reset, with only a gate for it in place, stays on the stack in use
    # although ISSEL:ISP points somewhere else.
    gate = 2 * (2048 + TRAP_ILLEGAL_INSTRUCTION)
    cases.append(session_case(
        "trap during start-up",
        [f"d 0x{gate:X} 0x0300", f"d 0x{gate + 1:X} 0x0201", "d issel 5", "d isp 0x1000", "d 0x10300 0"]
        + deposit_syllables(PROGRAM_ADDRESS, push(word(7)) + [ILLEGAL]) + [f"go 0x{PROGRAM_ADDRESS:X}"],
        {"ssel": 0, "sp": 0xFFF7, "fp": 0xFFF7, "psw": 0x0190}, stopped_at="01:0300.1"))

    # Rounding: 1/3 as float32 is 3EAAAAAB to nearest and 3EAAAAAA toward zero.
    third = push(float32(1.0), float32(3.0)) + [DIV]
    for name, setup, bits, mcr in (("nearest", [], 0x3EAAAAAB, 0x03E5),
                                   ("ORMC 0018: toward zero", push(word(0x18)) + [ORMC], 0x3EAAAAAA, 0x03FD),
                                   ("POPMC 03F0: up", push(word(0x3F0)) + [POPMC], 0x3EAAAAAB, 0x03F5),
                                   ("POPMC 03E8: down", push(word(0x3E8)) + [POPMC], 0x3EAAAAAA, 0x03ED)):
        cases.append(session_case(
            f"rounding {name}", deposit_syllables(PROGRAM_ADDRESS, setup + third + [OPCODE_HALT])
            + [f"go 0x{PROGRAM_ADDRESS:X}"], {"sp": 0xFFFE, "mcr": mcr},
            {0xFFFE: float32_from_bits(bits).memory_image()}))
    # Unmasking divide by zero: trap 10.
    cases.append(session_case(
        "ANDMC FEFF unmasks divide by zero",
        deposit_syllables(PROGRAM_ADDRESS, push(word(0xFEFF)) + [ANDMC] + push(float32(1.0), float32(0.0)) + [DIV])
        + [f"go 0x{PROGRAM_ADDRESS:X}"], {"sp": 0xFFFC, "mcr": 0x02E2}, trap=TRAP_FLOATING_POINT))
    # Unmasking everything does not raise the exception already recorded; FFF8 clears the record.
    cases.append(session_case(
        "clear the recorded exception",
        deposit_syllables(PROGRAM_ADDRESS, third + push(word(0xFC1F)) + [ANDMC, PSHMC] + push(word(0xFFF8))
                          + [ANDMC, OPCODE_HALT]) + [f"go 0x{PROGRAM_ADDRESS:X}"],
        {"sp": 0xFFFD, "mcr": 0}, {0xFFFD: word(5).memory_image()}))

    # The start-up example in docs/ARCHITECTURE.md. The user program is one illegal instruction,
    # whose handler (01:0300, through the new gate table) runs on the new interrupt stack.
    startup = (push(word(0x40)) + [POPCGT] + push(double_word(0x20000)) + [POPISP, ADDSD, 6]
               + push(*(word(number) for number in (0, 0, 0x8000, 3, 0, 0x100))) + [MKIR, RET])
    gate += 0x4000
    boot = (deposit_syllables(0, [ADDSD, 0x7D] + push(word(4)) + [CALLS]) + deposit_syllables(4, startup)
            + deposit_syllables(0x30100, [ILLEGAL])
            + [f"d 0x{gate:X} 0x0300", f"d 0x{gate + 1:X} 0x0201", "d 0x10300 0"])
    cases.append(session_case(
        "start a user program", boot + ["step 16"],
        {"csel": 3, "pc": 0x100, "ssel": 0, "sp": 0x8000, "fp": 0, "psw": 0, "cgtr": 0x40, "issel": 2, "isp": 0}))
    record = [(0x100, TAG_INTERRUPT_RECORD)] + [(number, TAG_CONTINUATION) for number in (0, 3, 0x8000, 0, 0)]
    cases.append(session_case(
        "trap from the started program", boot + ["go 0"], {"ssel": 2, "sp": 0xFFF8, "psw": 0x0190},
        {0x2FFF8: record + double_word(0x30100).memory_image()}, stopped_at="01:0300.1"))

    # From the second syllable of a word, CB is 0 after the instruction.
    for name, opcode, number, psw in (("POPSW", POPSW, 0xFFFF, 0xFFEF), ("ORSW", ORSW, 0x0010, 0x0180),
                                      ("ANDSW", ANDSW, 0xFFFF, 0x0180)):
        cases.append(session_case(
            f"{name} in the second syllable",
            deposit_syllables(PROGRAM_ADDRESS, push(word(number)) + [opcode])
            + [f"d pc 0x{PROGRAM_ADDRESS:X}", "step 2"], {"psw": psw, "sp": 0}, stopped_at="00:0102.0"))
    # Leaving supervisor mode: the next privileged instruction traps.
    cases.append(session_case(
        "ANDSW clears SVE", deposit_syllables(PROGRAM_ADDRESS, push(word(0xFF7F)) + [ANDSW, PSHPD])
        + [f"go 0x{PROGRAM_ADDRESS:X}"], {"psw": 0x0100, "sp": 0}, trap=TRAP_PRIVILEGED, stopped_at="00:0102.0"))

    # The critical section in docs/ARCHITECTURE.md. It starts the clock and waits for its TICK
    # bit with EIE clear, so an interrupt is pending; it is taken right after POPSW, before the
    # HLT, with the PSW and flags that PSHSW saved.
    clock_gate = 2 * (2048 + CLOCK_VECTOR)
    status = push(double_word(CLOCK_CONTROL_ADDRESS))
    test_tick = status + [LOAD_WORD_VIA_POINTER] + push(word(CLOCK_TICK)) + [AND, TST, BRANCH_IF_EQUAL]
    critical = ([PSHSW] + push(word(0xFFBF)) + [ANDSW] + push(word(0xC000)) + status + [STORE_VIA_POINTER]
                + test_tick + encode_displacement(-(len(test_tick) + 1)) + [POPSW])
    psw = PSW_SUPERVISOR | PSW_INTERRUPT_ENABLE
    end, code_byte = divmod(len(critical), 2)
    record = [(PROGRAM_ADDRESS + end, TAG_INTERRUPT_RECORD)] + [
        (value, TAG_CONTINUATION) for value in (0, code_byte << 8, 0, 0, psw | code_byte * PSW_CODE_BYTE)]
    cases.append(session_case(
        "interrupt held off by a critical section",
        [f"d 0x{clock_gate:X} 0x0300", f"d 0x{clock_gate + 1:X} 0x0201", "d 0x10300 0",
         f"d 0x{CLOCK_CONTROL_ADDRESS + 1:X} 1000", "d issel 2", f"d psw 0x{psw:X}"]
        + deposit_syllables(PROGRAM_ADDRESS, critical + [OPCODE_HALT]) + [f"go 0x{PROGRAM_ADDRESS:X}"],
        {"ssel": 2, "sp": 0xFFF8}, {0x2FFF8: record}, stopped_at="01:0300.1"))

    # Two page directories, 20 (table 21) and 22 (table 23), that map virtual page 5 to physical
    # pages 30 and 31, and the code, stack and page table pages to themselves.
    read = push(double_word(0x500)) + [LOAD_WORD_VIA_POINTER]
    setup = ["d 0x3000 0xAAAA", "d 0x3100 0xBBBB"]
    for directory, target in ((0x20, 0x30), (0x22, 0x31)):
        table = (directory + 1) << 8
        setup.append(f"d 0x{directory << 8:X} 0x{PRESENT | directory + 1:X}")
        setup += [f"d 0x{table + page:X} 0x{PRESENT | page:X}" for page in (PROGRAM_ADDRESS >> 8, 0x21, 0xFF)]
        setup.append(f"d 0x{table + 5:X} 0x{PRESENT | target:X}")
    paging = [f"d psw 0x{PSW_SUPERVISOR | PSW_INTERRUPT_STACK | PSW_VIRTUAL_MEMORY:X}", "d pdr 0x20",
              f"go 0x{PROGRAM_ADDRESS:X}"]
    cases.append(session_case(
        "switch page directories",
        setup + deposit_syllables(PROGRAM_ADDRESS, read + push(word(0x22)) + [POPPD] + read + [OPCODE_HALT]) + paging,
        {"sp": 0xFFFE, "pdr": 0x22}, {0xFFFE: [(0xBBBB, TAG_WORD), (0xAAAA, TAG_WORD)]}))
    cases.append(session_case(
        "POPPD of the same directory flushes the TLB",
        setup + deposit_syllables(
            PROGRAM_ADDRESS, read + push(word(PRESENT | 0x31), double_word(0x2105)) + [STORE_VIA_POINTER, PSHPD, POPPD]
            + read + [OPCODE_HALT]) + paging,
        {"sp": 0xFFFE, "pdr": 0x20}, {0xFFFE: [(0xBBBB, TAG_WORD), (0xAAAA, TAG_WORD)]}))
    # Turning paging on from a program, then off again: page 5 is physical page 5 without it.
    cases.append(session_case(
        "ORSW and ANDSW switch paging",
        setup + ["d 0x500 0xCCCC"]
        + deposit_syllables(PROGRAM_ADDRESS, push(word(0x20)) + [POPPD] + push(word(PSW_VIRTUAL_MEMORY)) + [ORSW] + read
                            + push(word(0xFFFF ^ PSW_VIRTUAL_MEMORY)) + [ANDSW] + read + [OPCODE_HALT])
        + [f"go 0x{PROGRAM_ADDRESS:X}"],
        {"sp": 0xFFFE, "pdr": 0x20}, {0xFFFE: [(0xCCCC, TAG_WORD), (0xAAAA, TAG_WORD)]}))
    # Changing VME does not flush the TLB: the entry for page 5 changes while paging is off, but the
    # old translation is still used once it is back on, until POPPD.
    vme_on, vme_off = push(word(PSW_VIRTUAL_MEMORY)) + [ORSW], push(word(0xFFFF ^ PSW_VIRTUAL_MEMORY)) + [ANDSW]
    remap = push(word(PRESENT | 0x31), double_word(0x2105)) + [STORE_VIA_POINTER]
    cases.append(session_case(
        "VME off and on keeps the TLB",
        setup + deposit_syllables(PROGRAM_ADDRESS, read + vme_off + remap + vme_on + read + [PSHPD, POPPD] + read
                                  + [OPCODE_HALT]) + paging,
        {"sp": 0xFFFD, "pdr": 0x20},
        {0xFFFD: [(0xBBBB, TAG_WORD), (0xAAAA, TAG_WORD), (0xAAAA, TAG_WORD)]}))
    # The same, with RET through an interrupt record turning paging back on. It continues at 00:0140.
    psw = PSW_SUPERVISOR | PSW_INTERRUPT_STACK | PSW_VIRTUAL_MEMORY
    returning = push(*(word(number) for number in (psw, 0, 0xFFFF, 0, 0, 0x140))) + [MKIR, RET]
    cases.append(session_case(
        "RET turning on VME keeps the TLB",
        setup + deposit_syllables(PROGRAM_ADDRESS, read + vme_off + remap + returning)
        + deposit_syllables(0x140, read + [OPCODE_HALT]) + ["d fp 0xFFF9"] + paging,
        {"sp": 0xFFFE, "psw": psw | PSW_CODE_BYTE if len(read) % 2 == 0 else psw},
        {0xFFFE: [(0xAAAA, TAG_WORD), (0xAAAA, TAG_WORD)]}))
    # FLSHPG: pages 5 and 6 are both cached and then remapped to page 31. Only the page the pointer
    # names is translated again; page 45 shares page 5's slot in the emulator's TLB.
    read_6 = push(double_word(0x600)) + [LOAD_WORD_VIA_POINTER]
    remap_6 = push(word(PRESENT | 0x31), double_word(0x2106)) + [STORE_VIA_POINTER]
    for name, pointer, selector, five, six in (
            ("far pointer", double_word(0x500), 0, 0xBBBB, 0xDDDD),
            ("far pointer into the page, top byte set", double_word(0xFF0005FF), 0, 0xBBBB, 0xDDDD),
            ("near pointer", word(0x5A5), 0, 0xBBBB, 0xDDDD),
            ("near pointer in another segment", word(0x500), 1, 0xAAAA, 0xDDDD),
            ("the other page", word(0x600), 0, 0xAAAA, 0xBBBB),
            ("a page that is not present", double_word(0x4500), 0, 0xAAAA, 0xDDDD)):
        cases.append(session_case(
            f"FLSHPG {name}",
            setup + [f"d 0x2106 0x{PRESENT | 0x32:X}", "d 0x3200 0xDDDD", f"d isel {selector}"]
            + deposit_syllables(PROGRAM_ADDRESS, read + read_6 + remap + remap_6 + push(pointer) + [FLSHPG] + read
                                + read_6 + [OPCODE_HALT]) + paging,
            {"sp": 0xFFFC, "pdr": 0x20},
            {0xFFFC: [(number, TAG_WORD) for number in (six, five, 0xDDDD, 0xAAAA)]}))
    # Entering a handler does not flush the TLB either: gate 2048 + 6, in the gate table at page 40, leads to 00:0140.
    gate = 0x4000 + 2 * (2048 + TRAP_ILLEGAL_INSTRUCTION)
    gate_page = gate >> 8
    cases.append(session_case(
        "a trap keeps the TLB",
        setup + [f"d 0x{0x2100 + gate_page:X} 0x{PRESENT | gate_page:X}", "d cgtr 0x40",
                 f"d 0x{gate:X} 0x0140", f"d 0x{gate + 1:X} 0x0200"]
        + deposit_syllables(PROGRAM_ADDRESS, read + remap + [ILLEGAL])
        + deposit_syllables(0x140, read + [OPCODE_HALT]) + paging,
        {"sp": 0xFFF6, "cgtr": 0x40}, {0xFFF6: [(0xAAAA, TAG_WORD)], 0xFFFF: [(0xAAAA, TAG_WORD)]}))
    return cases


def main():
    binary = binary_from_arguments()
    report = Report("control registers")
    all_cases = single_instruction_cases() + [fault_case(opcode) for opcode in NAMES] + program_cases()
    for (name, _, check), result in zip(all_cases, run_cases(binary, [commands for _, commands, _ in all_cases])):
        problems = check(result)
        report.check(name, not problems, "; ".join(problems))
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
