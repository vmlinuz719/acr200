"""
Helpers for testing the ACR 200 emulator through its console.

A test case is a list of console commands. run_cases() runs each case in a
fresh emulator process (it starts in a couple of milliseconds) and parses
what it printed into a Result: the registers and memory words it examined,
where CPU 0 stopped, and which trap, if any, ended in a double fault.

With no call gate table set up, every trap ends in a double fault that
names the trap, so a test that expects a trap only has to look for it.
"""

import concurrent.futures
import math
import os
import re
import struct
import subprocess
import sys

# Where test programs are put, and the stack values tests start from.
PROGRAM_ADDRESS = 0x100
STACK_END = 0x10000  # SP is 0000 after reset; the first push goes to FFFF

# Tags (see docs/ARCHITECTURE.md, section 2).
TAG_WORD = 0
TAG_DOUBLE_WORD = 1
TAG_FLOAT_32 = 2
TAG_FLOAT_64 = 3
TAG_FLOAT_80 = 4
TAG_ACTIVATION_RECORD = 7
TAG_INTERRUPT_RECORD = 8
TAG_CONTINUATION = 15

# PSW bits.
PSW_SUPERVISOR = 0x0080
PSW_FLAGS = 0x000F  # N, Z, V, C

# Opcodes the tests need by name.
OPCODE_HALT = 0x00
OPCODE_LOAD_CONSTANT_WORD = 0xC0

# Trap numbers.
TRAP_ILLEGAL_INSTRUCTION = 6
TRAP_TYPE_ERROR = 8
TRAP_FLOATING_POINT = 10
TRAP_DIVIDE_BY_ZERO = 11


# ---- Values ----------------------------------------------------------------

class Value:
    """A typed value: its tag and its words, least significant first."""

    def __init__(self, tag, words):
        self.tag = tag
        self.words = list(words)

    def push_syllables(self):
        """The load-constant instruction (C0-C4) that pushes this value."""
        return load_constant(self.tag, self.words)

    def memory_image(self):
        """(word, tag) pairs as the value sits on the stack, lowest address first."""
        image = []
        for index, word in enumerate(self.words):
            tag = self.tag if index == 0 else TAG_CONTINUATION
            image.append((word, tag))
        return image

    def __eq__(self, other):
        return isinstance(other, Value) and (self.tag, self.words) == (other.tag, other.words)

    def __repr__(self):
        return f"Value(tag={self.tag}, words=[{', '.join(f'{w:04X}' for w in self.words)}])"


def split_into_words(number, word_count):
    return [(number >> (16 * index)) & 0xFFFF for index in range(word_count)]


def join_words(words):
    number = 0
    for index, word in enumerate(words):
        number |= word << (16 * index)
    return number


def word(number):
    return Value(TAG_WORD, [number & 0xFFFF])


def double_word(number):
    return Value(TAG_DOUBLE_WORD, split_into_words(number & 0xFFFFFFFF, 2))


def integer(number, bit_count):
    """A word (16 bits) or double word (32 bits) holding `number`."""
    return word(number) if bit_count == 16 else double_word(number)


def float32_from_bits(bits):
    return Value(TAG_FLOAT_32, split_into_words(bits, 2))


def float32(number):
    """A Python float rounded to binary32 (to nearest even)."""
    bits = struct.unpack("<I", struct.pack("<f", number))[0]
    return float32_from_bits(bits)


def float64_from_bits(bits):
    return Value(TAG_FLOAT_64, split_into_words(bits, 4))


def float64(number):
    bits = struct.unpack("<Q", struct.pack("<d", number))[0]
    return float64_from_bits(bits)


def float80_from_parts(sign_and_exponent, significand):
    """An 80-bit extended float: 64-bit significand, then the sign and exponent word."""
    return Value(TAG_FLOAT_80, split_into_words(significand, 4) + [sign_and_exponent])


def float80(number):
    """A finite or infinite Python float as an 80-bit extended float (exact)."""
    sign = 0x8000 if math.copysign(1.0, number) < 0 else 0
    if math.isinf(number):
        return float80_from_parts(sign | 0x7FFF, 1 << 63)
    if number == 0:
        return float80_from_parts(sign, 0)
    fraction, exponent = math.frexp(abs(number))  # abs(number) = fraction * 2**exponent, 0.5 <= fraction < 1
    significand = int(fraction * (1 << 64))       # exact: a double has only 53 significant bits
    return float80_from_parts(sign | (exponent - 1 + 16383), significand)


def float_flags(number):
    """N and Z for a float result: N if negative (also -0, never a NaN), Z if zero."""
    if math.isnan(number):
        return (0, 0)
    return (int(math.copysign(1.0, number) < 0), int(number == 0))


# ---- Integer arithmetic reference -------------------------------------------

def signed(number, bit_count):
    """`number`, an unsigned number of `bit_count` bits, read as signed."""
    if number >> (bit_count - 1):
        return number - (1 << bit_count)
    return number


def sign_extend(number, from_bits, to_bits):
    return signed(number, from_bits) & ((1 << to_bits) - 1)


def negative_and_zero(result, bit_count):
    return (result >> (bit_count - 1), int(result == 0))


# ---- Building programs -----------------------------------------------------

def load_constant(tag, words):
    syllables = [OPCODE_LOAD_CONSTANT_WORD + tag]
    for word_value in words:
        syllables += [word_value >> 8, word_value & 0xFF]
    return syllables


def encode_displacement(displacement):
    """One syllable for -64..63, otherwise two (see docs/ARCHITECTURE.md)."""
    if -64 <= displacement <= 63:
        return [displacement & 0x7F]
    encoded = displacement & 0x7FFF
    return [0x80 | (encoded >> 8), encoded & 0xFF]


def syllables_to_words(syllables):
    """Pack syllables into words, high byte first, padding with a zero syllable."""
    padded = list(syllables) + [0] * (len(syllables) % 2)
    return [(padded[index] << 8) | padded[index + 1] for index in range(0, len(padded), 2)]


def deposit_syllables(word_address, syllables):
    """Console commands that put `syllables` into memory from `word_address`."""
    return [f"d 0x{word_address + index:X} 0x{value:04X}"
            for index, value in enumerate(syllables_to_words(syllables))]


def deposit_memory_image(word_address, image):
    """Console commands that put (word, tag) pairs into memory from `word_address`."""
    return [f"d 0x{word_address + index:X} 0x{value:04X} tag={tag}"
            for index, (value, tag) in enumerate(image)]


def stack_image(values):
    """The (word, tag) pairs of values pushed in order: the last one is on top."""
    image = []
    for value in reversed(values):
        image += value.memory_image()
    return image


def code_location(word_address, syllable):
    """A code address as the console prints it, e.g. 00:0101.1."""
    return f"{word_address >> 16:02X}:{word_address & 0xFFFF:04X}.{syllable}"


def syllable_location(syllable_index, base_word_address=PROGRAM_ADDRESS):
    """The location of the syllable `syllable_index` syllables after the base."""
    return code_location(base_word_address + syllable_index // 2, syllable_index % 2)


# ---- Running the emulator --------------------------------------------------

class Result:
    """What one console session printed, parsed."""

    REGISTER_LINE = re.compile(r"^cpu0 (\w+): ([0-9A-F]+)$", re.M)
    MEMORY_LINE = re.compile(r"^([0-9A-F]{5}): ([0-9A-F]{4})  tag ([0-9A-F])", re.M)
    STOP_LINE = re.compile(r"cpu0: (?:halted  )?at (\S+)")
    DOUBLE_FAULT_LINE = re.compile(r"cpu0: double fault: .* while entering the handler for trap (\d+)")

    def __init__(self, text):
        self.text = text
        self.registers = {}  # the last value printed for each register
        for name, value in self.REGISTER_LINE.findall(text):
            self.registers[name] = int(value, 16)
        self.memory = {}     # address -> (word, tag)
        for address, value, tag in self.MEMORY_LINE.findall(text):
            self.memory[int(address, 16)] = (int(value, 16), int(tag, 16))
        stops = self.STOP_LINE.findall(text)
        self.stopped_at = stops[-1] if stops else None
        double_fault = self.DOUBLE_FAULT_LINE.search(text)
        self.double_fault = "double fault" in text
        self.trap = int(double_fault.group(1)) if double_fault else None

    def flags(self):
        """(N, Z, V, C) from the last PSW examined."""
        psw = self.registers["psw"]
        return ((psw >> 3) & 1, (psw >> 2) & 1, (psw >> 1) & 1, psw & 1)

    def words(self, first_address, last_address):
        """The (word, tag) pairs examined from first_address to last_address."""
        return [self.memory.get(address) for address in range(first_address, last_address + 1)]


def run_commands(binary, commands):
    script = "\n".join(commands) + "\nexit\n"
    completed = subprocess.run([binary], input=script, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, timeout=30)
    return Result(completed.stdout)


def run_cases(binary, command_lists):
    """Run each list of commands in its own emulator; results in the same order."""
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        return list(pool.map(lambda commands: run_commands(binary, commands), command_lists))


# ---- Reporting -------------------------------------------------------------

def describe_image(image):
    return "[" + ", ".join("-" if entry is None else f"{entry[0]:04X}/{entry[1]:X}" for entry in image) + "]"


class Report:
    """Counts cases and failures, printing the first few failures in full."""

    FAILURES_SHOWN = 12

    def __init__(self, suite_name):
        self.suite_name = suite_name
        self.case_count = 0
        self.failure_count = 0

    def check(self, case_name, passed, details=""):
        self.case_count += 1
        if passed:
            return
        self.failure_count += 1
        if self.failure_count <= self.FAILURES_SHOWN:
            print(f"FAIL {self.suite_name}: {case_name}: {details}")

    def finish(self):
        """Print the summary and return the process exit status."""
        print(f"{self.suite_name}: {self.case_count} cases, {self.failure_count} failures")
        return 1 if self.failure_count else 0


def binary_from_arguments():
    if len(sys.argv) != 2:
        sys.exit(f"usage: {sys.argv[0]} path/to/acr200")
    return sys.argv[1]
