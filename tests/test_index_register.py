"""
Tests for the index register instructions: POPX (A2), POPXS (A3), PSHX
(A4), PSHXL (A5) and PSHXS (A6).

Each case runs one instruction and checks IX, ISEL, SP, the flags, the next
code address and the stack memory. The last cases are short programs.
"""

from acr200 import *

POPX, POPXS, PSHX, PSHXL, PSHXS = 0xA2, 0xA3, 0xA4, 0xA5, 0xA6

START = 0x8000
WINDOW = 8                 # words examined on each side of the starting SP
OLD_INDEX = (0x5A, 0x1234)  # ISEL, IX before each case
TRAP_BUS_ERROR = 0
IO_PAGE_SELECTOR = 0x0F     # 0F:F100 is in the I/O page, where there is no device


def make_case(name, opcode, top=None, pushed=None, new_index=None, trap=None,
              flags=PSW_FLAGS, psw=PSW_SUPERVISOR, start=START, old_index=OLD_INDEX):
    """`top` is the value at the starting SP, `pushed` the one the instruction should push."""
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
    commands += [f"d isel 0x{old_index[0]:X}", f"d ix 0x{old_index[1]:X}", f"d sp 0x{start:X}",
                 f"d psw 0x{psw | flags:X}", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 1", "e sp psw ix isel"]
    commands += [f"e 0x{address:X}" for address in addresses]
    want_index = new_index or old_index
    location = syllable_location(0 if trap is not None else 1)

    def check(result):
        registers = result.registers
        found = []
        if result.trap != trap:
            found.append(f"trap {result.trap}, want {trap}")
        if (registers["isel"], registers["ix"]) != want_index:
            found.append(f"isel:ix {registers['isel']:02X}:{registers['ix']:04X}, want {want_index}")
        if registers["sp"] != expected_sp & 0xFFFF:
            found.append(f"sp {registers['sp']:04X}, want {expected_sp & 0xFFFF:04X}")
        if registers["psw"] & PSW_FLAGS != flags:
            found.append(f"psw {registers['psw']:04X}")
        if result.stopped_at != location:
            found.append(f"stopped at {result.stopped_at}, want {location}")
        got = [result.memory.get(address) for address in addresses]
        if got != image:
            found.append(f"stack {describe_image(got)}, want {describe_image(image)}")
        return found

    return name, commands, check


def single_instruction_cases():
    found = []
    selector, _ = OLD_INDEX
    for flags in (0, PSW_FLAGS):
        for psw in (PSW_SUPERVISOR, 0):  # none of them is privileged
            for start in (START, 0x0000, 0x0001, 0xFFFF):  # SP wraps within SSEL
                options = {"flags": flags, "psw": psw, "start": start}
                where = f"at {start:X}, psw {psw | flags:X}"
                for number in (0, 0x4321, 0x8000, 0xFFFF):
                    found.append(make_case(f"POPX word {number:X} {where}", POPX, word(number),
                                           new_index=(selector, number), **options))
                    found.append(make_case(f"POPXS {number:X} {where}", POPXS, word(number),
                                           new_index=(number & 0xFF, OLD_INDEX[1]), **options))
                for number in (0, 0x00ABCDEF, 0xFFFFFFFF, 0x12345678):  # the top 8 bits are ignored
                    found.append(make_case(f"POPX double word {number:X} {where}", POPX, double_word(number),
                                           new_index=(number >> 16 & 0xFF, number & 0xFFFF), **options))
                for index in (OLD_INDEX, (0, 0), (0xFF, 0xFFFF), (0x80, 0x0001)):
                    far = double_word(index[0] << 16 | index[1])
                    for name, opcode, pushed in (("PSHX", PSHX, word(index[1])), ("PSHXL", PSHXL, far),
                                                 ("PSHXS", PSHXS, word(index[0]))):
                        found.append(make_case(f"{name} {index} {where}", opcode, pushed=pushed,
                                               old_index=index, **options))
    others = [float32(1.0), float64(1.0), float80(1.0), Value(5, [0]), Value(6, [0, 0]),
              Value(TAG_ACTIVATION_RECORD, [0] * 3), Value(TAG_INTERRUPT_RECORD, [0] * 6), Value(9, [0]),
              Value(TAG_CONTINUATION, [0])]
    for value in others:
        found.append(make_case(f"POPX tag {value.tag}", POPX, value, trap=TRAP_TYPE_ERROR))
    for value in others + [double_word(1)]:
        found.append(make_case(f"POPXS tag {value.tag}", POPXS, value, trap=TRAP_TYPE_ERROR))
    return found


def fault_case(name, opcode):
    """The stack is where there is no memory: a bus error that changes nothing."""
    commands = (["reset"] + deposit_syllables(PROGRAM_ADDRESS, [opcode])
                + [f"d isel 0x{OLD_INDEX[0]:X}", f"d ix 0x{OLD_INDEX[1]:X}", f"d ssel 0x{IO_PAGE_SELECTOR:X}",
                   "d sp 0xF100", f"d pc 0x{PROGRAM_ADDRESS:X}", "step 1", "e sp ix isel"])

    def check(result):
        got = (result.trap, result.registers["sp"], result.registers["isel"], result.registers["ix"])
        return [] if got == (TRAP_BUS_ERROR, 0xF100, *OLD_INDEX) else [f"got {got}"]

    return f"{name} without stack memory", commands, check


def program_case(name, syllables, memory, expected_stack, expected_index):
    """Run a program to its HLT and compare the whole stack and ISEL:IX."""
    image = stack_image(expected_stack)
    commands = ["reset"] + deposit_syllables(PROGRAM_ADDRESS, syllables + [OPCODE_HALT])
    commands += [f"d 0x{address:X} 0x{value:X}" for address, value in memory.items()]
    commands += [f"go 0x{PROGRAM_ADDRESS:X}", "e sp ix isel"]
    if image:
        commands.append(f"e 0x{STACK_END - len(image):X}-0xFFFF")

    def check(result):
        registers = result.registers
        got = result.words(STACK_END - len(image), 0xFFFF)
        passed = (got == image and registers["sp"] == (STACK_END - len(image)) & 0xFFFF
                  and (registers["isel"], registers["ix"]) == expected_index)
        return [] if passed else [result.text]

    return name, commands, check


def program_cases():
    far = double_word(0x010300).push_syllables()
    return [
        program_case("load through a new base", far + [POPX, 0x30, 2], {0x10302: 0xBEEF}, [word(0xBEEF)], (1, 0x300)),
        program_case("LDA IX+4, POPX carries into ISEL",
                     double_word(0x01FFFE).push_syllables() + [POPX, 0x4E, 4, POPX], {}, [], (2, 2)),
        program_case("separate halves", word(0x300).push_syllables() + [POPX] + word(1).push_syllables()
                     + [POPXS, PSHXS, PSHX, PSHXL], {}, [word(1), word(0x300), double_word(0x010300)], (1, 0x300)),
        program_case("save and restore", far + [POPX, PSHXL] + word(7).push_syllables() + [POPX, POPX], {}, [],
                     (1, 0x300)),
    ]


def main():
    binary = binary_from_arguments()
    report = Report("index register")
    all_cases = single_instruction_cases() + program_cases()
    all_cases += [fault_case(name, opcode) for name, opcode in
                  (("POPX", POPX), ("POPXS", POPXS), ("PSHX", PSHX), ("PSHXL", PSHXL), ("PSHXS", PSHXS))]
    for (name, _, check), result in zip(all_cases, run_cases(binary, [commands for _, commands, _ in all_cases])):
        problems = check(result)
        report.check(name, not problems, "; ".join(problems))
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
