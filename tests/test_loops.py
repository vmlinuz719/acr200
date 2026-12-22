"""
Tests for the loop instructions SOBGTR (5E) and AOBLEQ (5F).

The counter sits in a frame slot at SSEL:(FP + dispA), with its tags. Each
case runs one loop instruction with HLTs at the fall-through and branch
targets, then checks where CPU 0 stopped, the counter written back, and
the flags: N, Z and V from the result, C unchanged.
"""

from acr200 import *

OPCODE_SUBTRACT_ONE_AND_BRANCH_IF_GREATER = 0x5E  # SOBGTR
OPCODE_ADD_ONE_AND_BRANCH_IF_LESS_OR_EQUAL = 0x5F  # AOBLEQ

FRAME_POINTER = 0xFF00
BRANCH_DISPLACEMENT = 5  # syllables

COUNTERS = {
    16: [0, 1, 2, 0x7FFF, 0x8000, 0x8001, 0xFFFF, 0xFFFE],
    32: [0, 1, 2, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF],
}


def run_loop_instruction(opcode, counter, counter_displacement, starting_flags):
    """Console commands for one case, and the syllable indexes of the two HLTs."""
    program = [opcode] + encode_displacement(counter_displacement) + encode_displacement(BRANCH_DISPLACEMENT)
    fall_through_halt = len(program)
    taken_halt = fall_through_halt + BRANCH_DISPLACEMENT
    program += [OPCODE_HALT] * (taken_halt - fall_through_halt + 1)

    counter_address = (FRAME_POINTER + counter_displacement) & 0xFFFF
    commands = ["reset", f"d fp 0x{FRAME_POINTER:X}", f"d sp 0x{FRAME_POINTER - 0x80:X}"]
    commands += deposit_memory_image(counter_address, counter.memory_image())
    commands += deposit_syllables(PROGRAM_ADDRESS, program)
    commands += [f"d psw 0x{PSW_SUPERVISOR | starting_flags:04X}", f"go 0x{PROGRAM_ADDRESS:X}",
                 f"e psw 0x{counter_address:X}-0x{counter_address + len(counter.words) - 1:X}"]
    return commands, counter_address, fall_through_halt, taken_halt


def main():
    binary = binary_from_arguments()
    cases = []
    command_lists = []

    instructions = [("SOBGTR", OPCODE_SUBTRACT_ONE_AND_BRANCH_IF_GREATER, -1),
                    ("AOBLEQ", OPCODE_ADD_ONE_AND_BRANCH_IF_LESS_OR_EQUAL, +1)]
    # Short and long counter displacements, positive and negative.
    displacements = [3, -2, 0x100]
    for mnemonic, opcode, step in instructions:
        for bit_count in (16, 32):
            mask = (1 << bit_count) - 1
            for number in COUNTERS[bit_count]:
                for counter_displacement in displacements:
                    for starting_carry in (0, 1):
                        result = (number + step) & mask
                        true_result = signed(number, bit_count) + step
                        overflow = int(true_result != signed(result, bit_count))
                        if step < 0:
                            taken = signed(result, bit_count) > 0
                        else:
                            taken = signed(result, bit_count) <= 0
                        expected_flags = negative_and_zero(result, bit_count) + (overflow, starting_carry)
                        commands, address, fall_through, taken_halt = run_loop_instruction(
                            opcode, integer(number, bit_count), counter_displacement, starting_carry)
                        name = f"{mnemonic} {number:X}/{bit_count} at FP{counter_displacement:+d} C={starting_carry}"
                        halt = taken_halt if taken else fall_through
                        cases.append((name, address, integer(result, bit_count), halt, expected_flags, None))
                        command_lists.append(commands)

        # A counter of any other type is a type error that changes nothing.
        for counter in (float32(1.0), float64(2.0)):
            commands, address, fall_through, taken_halt = run_loop_instruction(opcode, counter, 3, 1)
            name = f"{mnemonic} with a float counter (tag {counter.tag})"
            cases.append((name, address, counter, 0, (0, 0, 0, 1), TRAP_TYPE_ERROR))
            command_lists.append(commands)

    results = run_cases(binary, command_lists)
    report = Report("loops")
    for (name, address, expected_counter, halt, expected_flags, expected_trap), result in zip(cases, results):
        counter_image = result.words(address, address + len(expected_counter.words) - 1)
        if expected_trap is None:
            expected_stop = syllable_location(halt + 1)  # the HLT has been fetched
        else:
            expected_stop = syllable_location(0)         # rewound to the instruction
        passed = (counter_image == expected_counter.memory_image()
                  and result.flags() == expected_flags
                  and result.trap == expected_trap
                  and result.stopped_at == expected_stop)
        report.check(name, passed,
                     f"got counter {describe_image(counter_image)} flags {result.flags()} trap {result.trap} "
                     f"stop {result.stopped_at}; want {describe_image(expected_counter.memory_image())} "
                     f"flags {expected_flags} trap {expected_trap} stop {expected_stop}")
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
