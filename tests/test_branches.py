"""
Tests for BR and the conditional branches (50, 52-5D).

Each branch is tried with all 16 combinations of N, Z, V and C. The program
is the branch with a displacement of 4 syllables, a HLT where it falls
through, and a HLT where it lands; where CPU 0 stops shows whether the
branch was taken.
"""

from acr200 import *

# Opcode: (mnemonic, condition on the flags).
BRANCHES = {
    0x50: ("BR", lambda n, z, v, c: True),
    0x52: ("BEQL", lambda n, z, v, c: z),
    0x53: ("BNEQ", lambda n, z, v, c: not z),
    0x54: ("BLSS", lambda n, z, v, c: n != v),
    0x55: ("BGEQ", lambda n, z, v, c: n == v),
    0x56: ("BLEQ", lambda n, z, v, c: z or n != v),
    0x57: ("BGTR", lambda n, z, v, c: (not z) and n == v),
    0x58: ("BLSSU", lambda n, z, v, c: not c),
    0x59: ("BGEQU", lambda n, z, v, c: c),
    0x5A: ("BLEQU", lambda n, z, v, c: (not c) or z),
    0x5B: ("BGTRU", lambda n, z, v, c: c and not z),
    0x5C: ("BVS", lambda n, z, v, c: v),
    0x5D: ("BVC", lambda n, z, v, c: not v),
}

DISPLACEMENT = 4  # syllables, from the syllable after the branch


def main():
    binary = binary_from_arguments()

    # Syllables: 0 branch, 1 displacement, 2 HLT (fall through), ..., 6 HLT (taken).
    fall_through_halt = 2
    taken_halt = fall_through_halt + DISPLACEMENT

    cases = []
    command_lists = []
    for opcode, (mnemonic, condition) in sorted(BRANCHES.items()):
        for flags in range(16):
            program = [opcode, DISPLACEMENT] + [OPCODE_HALT] * (taken_halt - 1)
            command_lists.append(["reset"] + deposit_syllables(PROGRAM_ADDRESS, program)
                                 + [f"d psw 0x{PSW_SUPERVISOR | flags:04X}", f"go 0x{PROGRAM_ADDRESS:X}"])
            cases.append((mnemonic, condition, flags))
    results = run_cases(binary, command_lists)

    report = Report("branches")
    for (mnemonic, condition, flags), result in zip(cases, results):
        n, z, v, c = bool(flags & 8), bool(flags & 4), bool(flags & 2), bool(flags & 1)
        halt = taken_halt if condition(n, z, v, c) else fall_through_halt
        expected_stop = syllable_location(halt + 1)  # the HLT has been fetched
        report.check(f"{mnemonic} with NZVC {flags:04b}", result.stopped_at == expected_stop,
                     f"stopped at {result.stopped_at}, want {expected_stop}")
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
