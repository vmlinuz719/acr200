"""
Tests for the console terminal (tty0): output that waits for READY and output that
does not, transmit interrupts, output under "step", and, on a pseudo-terminal, input.
"""

import pty
import select
import time

from acr200 import *

RECEIVE_STATUS, RECEIVE_DATA, TRANSMIT_STATUS, TRANSMIT_DATA = range(4)
TERMINAL = 0xFF000
TERMINAL_VECTOR = 0x40
INTERRUPT_ENABLE = 0x4000
PSW_INTERRUPT_ENABLE = 0x0040
SLICE_ADDRESS, DONE_ADDRESS, HANDLER_ADDRESS, TEXT_ADDRESS = 0x300, 0x310, 0x200, 0x7000

OPCODE_STORE_BY_POINTER, OPCODE_LOAD_WORD_BY_POINTER, OPCODE_LOAD_SLICE_BY_POINTER = 0x03, 0x18, 0x1D
OPCODE_GET, OPCODE_TEST, OPCODE_RETURN = 0x68, 0x86, 0x40
OPCODE_BRANCH, BRANCH_EQUAL, BRANCH_NOT_EQUAL, BRANCH_NOT_NEGATIVE = 0x50, 0x52, 0x53, 0x55


def push(*values):
    return [syllable for value in values for syllable in value.push_syllables()]


def store(value, address):
    return push(value, address) + [OPCODE_STORE_BY_POINTER]


def wait_for(status_register):
    """LDW IX+n; TST; BGEQ back: until READY, the sign bit, is set."""
    return [0x30, status_register, OPCODE_TEST, BRANCH_NOT_NEGATIVE, 0x7B]


POINT_TO_TERMINAL = push(double_word(TERMINAL)) + [0xA2]  # POPX


def text_commands(text):
    """The text in memory, and at SLICE_ADDRESS a slice of it."""
    return (deposit_syllables(TEXT_ADDRESS, text)
            + [f"d 0x{SLICE_ADDRESS + index:X} 0x{value:X}" for index, value in enumerate((TEXT_ADDRESS, 0, len(text)))])


def print_program(before_each=()):
    body = [*before_each, OPCODE_GET, 0x06, TRANSMIT_DATA, BRANCH_NOT_EQUAL]  # GETC; ST IX+3; BNEQ
    return (push(word(SLICE_ADDRESS)) + [OPCODE_LOAD_SLICE_BY_POINTER] + POINT_TO_TERMINAL
            + body + encode_displacement(-len(body) - 1) + [OPCODE_HALT])


def printed(result):
    return result.text.split("\nAll CPUs halted")[0]


def dropped(result):
    return int(re.search(r"output: transmit ready yes, characters dropped (\d+)", result.text).group(1))


def check_output(binary, report):
    text = "".join(chr(0x41 + index * 7 % 26) for index in range(5000))
    data = text_commands(text.encode())

    # The last character is written just before HLT, so it must be sent although the machine stops.
    result = run_commands(binary, data + deposit_syllables(PROGRAM_ADDRESS, print_program(wait_for(TRANSMIT_STATUS)))
                          + [f"go 0x{PROGRAM_ADDRESS:X}", "show tty0"])
    report.check("printing when READY", printed(result) == text and dropped(result) == 0, result.text[-300:])

    result = run_commands(binary, data + deposit_syllables(PROGRAM_ADDRESS, print_program())
                          + [f"go 0x{PROGRAM_ADDRESS:X}", "show tty0"])
    remaining = iter(text)
    in_order = all(character in remaining for character in printed(result))
    report.check("printing without waiting", in_order and 0 < dropped(result) == len(text) - len(printed(result)),
                 f"{len(printed(result))} printed, {dropped(result)} dropped")

    # step runs no device threads: characters appear at once, and READY stays set.
    result = run_commands(binary, text_commands(b"stepped")
                          + deposit_syllables(PROGRAM_ADDRESS, print_program(wait_for(TRANSMIT_STATUS)))
                          + [f"d pc 0x{PROGRAM_ADDRESS:X}", f"step {4 + 6 * 7}", "show tty0"])
    report.check("printing under step", result.text.startswith("stepped") and dropped(result) == 0, result.text)


def check_transmit_interrupts(binary, report):
    """The handler sends one character per interrupt; after the last it disables them and sets a flag."""
    text = "".join(chr(0x61 + index * 5 % 26) for index in range(3000))
    finish = store(word(0), double_word(TERMINAL + TRANSMIT_STATUS)) + store(word(1), word(DONE_ADDRESS))
    handler = (push(word(SLICE_ADDRESS)) + [OPCODE_LOAD_SLICE_BY_POINTER, OPCODE_GET]
               + push(double_word(TERMINAL + TRANSMIT_DATA)) + [OPCODE_STORE_BY_POINTER]
               + push(word(SLICE_ADDRESS)) + [OPCODE_STORE_BY_POINTER]
               + [BRANCH_NOT_EQUAL, len(finish)] + finish + [OPCODE_RETURN])
    wait = push(word(DONE_ADDRESS)) + [OPCODE_LOAD_WORD_BY_POINTER, OPCODE_TEST, BRANCH_EQUAL]
    program = (store(word(INTERRUPT_ENABLE), double_word(TERMINAL + TRANSMIT_STATUS))
               + wait + encode_displacement(-len(wait) - 1) + [OPCODE_HALT])
    gate_table = 0x5000
    gate = gate_table + 2 * (2048 + TERMINAL_VECTOR)
    result = run_commands(binary, text_commands(text.encode()) + deposit_syllables(HANDLER_ADDRESS, handler)
                          + deposit_syllables(PROGRAM_ADDRESS, program)
                          + [f"d 0x{DONE_ADDRESS:X} 0", f"d 0x{gate:X} 0x{HANDLER_ADDRESS:X}", f"d 0x{gate + 1:X} 0x0200",
                             f"d cgtr 0x{gate_table >> 8:X}", "d isp 0x1000",
                             f"d psw 0x{PSW_SUPERVISOR | PSW_INTERRUPT_ENABLE:X}", f"go 0x{PROGRAM_ADDRESS:X}",
                             "show tty0", "e sp"])
    report.check("printing with transmit interrupts", printed(result) == text and dropped(result) == 0
                 and result.registers["sp"] == 0 and result.trap is None, result.text[-300:])


def check_input(binary, report):
    """A program that echoes, on a pseudo-terminal; Ctrl-E ends it."""
    program = POINT_TO_TERMINAL + wait_for(RECEIVE_STATUS) + [0x30, RECEIVE_DATA] + wait_for(TRANSMIT_STATUS)
    body = len(program) - len(POINT_TO_TERMINAL) + 3
    program += [0x06, TRANSMIT_DATA, OPCODE_BRANCH] + encode_displacement(-body - 1)
    controller, terminal = pty.openpty()
    emulator = subprocess.Popen([binary], stdin=terminal, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def read_until(text):
        received = b""
        deadline = time.monotonic() + 10
        while text not in received and time.monotonic() < deadline:
            if select.select([emulator.stdout], [], [], 0.1)[0]:
                received += os.read(emulator.stdout.fileno(), 4096)
        return received

    try:
        commands = deposit_syllables(PROGRAM_ADDRESS, program) + ["show tty0"]
        os.write(controller, ("\n".join(commands) + "\n").encode())
        ready = b"transmit ready yes" in read_until(b"output: transmit ready")
        os.write(controller, f"go 0x{PROGRAM_ADDRESS:X}\n".encode())
        time.sleep(0.5)  # for the terminal to be in raw mode; the prompt would take the keys
        echoed = b""
        for key in (b"H", b"i", b"\x03", b"!"):  # Ctrl-C goes to the program too
            os.write(controller, key)
            echoed += read_until(key)[-1:]
        os.write(controller, b"\x05")
        stopped = b"Stopped by Ctrl-E" in read_until(b"cpu0:")
        report.check("echoing keys", ready and echoed == b"Hi\x03!" and stopped, f"{ready} {echoed} {stopped}")
        os.write(controller, b"exit\n")
        emulator.wait(timeout=10)
    finally:
        emulator.kill()
        emulator.wait()
        emulator.stdout.close()
        os.close(controller)
        os.close(terminal)


def main():
    binary = binary_from_arguments()
    report = Report("terminal")
    check_output(binary, report)
    check_transmit_interrupts(binary, report)
    check_input(binary, report)
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
