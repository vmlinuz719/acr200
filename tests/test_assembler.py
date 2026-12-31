"""
Tests the customasm definition of the instruction set (asm/acr200.asm).

The opcodes of the instructions without an addressing mode are read from
src/isa.c, so an instruction added to the emulator but not to the assembler
fails here. Float constants are compared with struct (float32 and float64)
or an exact reference (float80). Strings, BCD numbers and slices are compared
with Python's, and used by a program run in the emulator.

customasm is found through the CUSTOMASM environment variable or the PATH;
without it the suite is skipped.
"""

import fractions
import pathlib
import random
import shutil
import tempfile

from acr200 import *

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFINITION = ROOT / "asm" / "acr200.asm"

TYPE_CODES = {"W": 0, "L": 1, "SF": 2, "DF": 3, "EF": 4, "CS": 5, "PS": 6}
DISPLACEMENTS = (0, 1, 5, 63, 64, 100, 16383, -1, -64, -65, -16384)
FLOATS_PER_FORMAT = 150


def opcodes_from_emulator():
    text = (ROOT / "src" / "isa.c").read_text()
    return {name: int(code, 16) for name, code in re.findall(r"#define OPCODE_(\w+)\s+0x([0-9A-F]{2})\b", text)}


def float80_from_fraction(value, negative):
    """A positive fraction as float80, rounded to nearest even (no overflow)."""
    exponent = value.numerator.bit_length() - value.denominator.bit_length()
    if fractions.Fraction(2) ** exponent > value:
        exponent -= 1
    exponent = max(exponent, -16382)
    significand = round(value / fractions.Fraction(2) ** (exponent - 63))  # round() is to nearest even
    if significand == 1 << 64:
        significand >>= 1
        exponent += 1
    biased = exponent + 16383 if significand >> 63 else 0
    return float80_from_parts((0x8000 if negative else 0) | biased, significand)


def value_bytes(value):
    return [byte for word_value in value.words for byte in (word_value >> 8, word_value & 0xFF)]


def boundary_encodings(displacement):
    """
    The valid encodings of a forward distance that may depend on its own size.
    At exactly 63 the longer form moves the target one syllable further away,
    out of the short form's reach, so both sizes are consistent and customasm
    may settle on either.
    """
    encodings = [encode_displacement(displacement)]
    if displacement == 63:
        encodings.append([0x80, 63])
    return encodings


def instruction_cases():
    """(source, expected syllables) for every operand form; a source listed twice has two valid encodings."""
    cases = []
    opcodes = opcodes_from_emulator()
    with_operands = {"RETDL", "ADDSD", "SOBGTR", "AOBLEQ", "LDCW", "LDCL", "LDCSF", "LDCDF", "LDCEF"}
    loops = {"SOBGTR", "AOBLEQ"}
    branches = {name for name, code in opcodes.items() if 0x50 <= code <= 0x5D}

    for name, code in opcodes.items():
        if name not in with_operands | branches:
            cases.append((name, [code]))
    for type_code, name in enumerate(("LDZW", "LDZL", "LDZSF", "LDZDF", "LDZEF")):
        cases.append((name, [0xD0 + type_code]))

    # Addressing modes
    families = [("ST", "(IX)+", 0x00), ("LDA", "(IX)", 0x48)]
    families += [(f"LD{name}", "(IX)+", code) for name, code in TYPE_CODES.items()]
    for name, mode_1, base in families:
        def opcode(mode):
            return 0x00 | mode << 3 | base if name not in ("ST", "LDA") else base + mode
        for mode, operand in ((1, mode_1), (2, "IX[TOS]"), (3, "(TOS)")):
            cases.append((f"{name} {operand}", [opcode(mode)]))
        cases += [(f"{name} (FP)", [opcode(5), 0, 0]), (f"{name} (FP+3)", [opcode(5), 3, 0]),
                  (f"{name} (FP)-2", [opcode(5), 0, 0x7E])]
        for a in DISPLACEMENTS:
            for b in DISPLACEMENTS:
                cases.append((f"{name} (FP{a:+d}){b:+d}", [opcode(5)] + encode_displacement(a) + encode_displacement(b)))
        for mode, register in ((4, "FP"), (6, "IX")) + (((0, "SP"),) if name == "LDA" else ()):
            cases.append((f"{name} {register}", [opcode(mode), 0]))
            for d in DISPLACEMENTS:
                cases.append((f"{name} {register}{d:+d}", [opcode(mode)] + encode_displacement(d)))
        # PC-relative: words from the word holding the syllable after the instruction.
        # That is word 1 here, whether the instruction takes two syllables or three
        # (then x, after the alignment, is one word further on).
        for gap in (0, 1, 62, 63, 64, 200):
            encodings = [encode_displacement(gap if gap <= 63 else gap + 1)]
            if gap == 63:
                encodings.append(encode_displacement(64))  # also consistent; see boundary_encodings()
            for encoded in encodings:
                padding = [0] * (len(encoded) - 1)
                cases.append((f"{name} [x]\n#align 16\n#res {2 * gap}\nx: NOP",
                              [opcode(7)] + encoded + padding + [0] * (2 * gap) + [0xE0]))
        cases.append((f"x: NOP\nNOP\n{name} [x]", [0xE0, 0xE0, opcode(7), 0x7E]))
        cases.append((f"x: NOP\n{name} [x]", [0xE0, opcode(7), 0x7F]))
        cases.append((f"x: #res 200\n{name} [x]", [0] * 200 + [opcode(7), 0xFF, 0x9B]))

    # Branches: the displacement counts from the end of the instruction
    for name in sorted(branches):
        code = opcodes[name]
        for gap in (0, 1, 63, 64, 16383):
            for encoded in boundary_encodings(gap):
                cases.append((f"{name} x\n#res {gap}\nx: NOP", [code] + encoded + [0] * gap + [0xE0]))
        for gap in (0, 62, 63, 200):  # syllables between the target and the branch
            size = 2 if gap + 2 <= 64 else 3
            cases.append((f"x: #res {gap}\n{name} x", [0] * gap + [code] + encode_displacement(-gap - size)))
    for name in sorted(loops):
        code = opcodes[name]
        for counter in (3, -4, 64, -65):
            for gap in (0, 63, 64):
                for encoded in boundary_encodings(gap):
                    cases.append((f"{name} FP{counter:+d}, x\n#res {gap}\nx: NOP",
                                  [code] + encode_displacement(counter) + encoded + [0] * gap + [0xE0]))
            size = 2 + len(encode_displacement(counter))
            for gap in (0, 64 - size, 65 - size):
                total = gap + size if gap + size <= 64 else gap + size + 1
                cases.append((f"x: #res {gap}\n{name} FP{counter:+d}, x",
                              [0] * gap + [code] + encode_displacement(counter) + encode_displacement(-total)))
        cases.append((f"x: {name} FP, x", [code, 0, 0x7D]))

    # Immediates
    for d in DISPLACEMENTS:
        cases.append((f"ADDSD {d}", [opcodes["ADDSD"]] + encode_displacement(d)))
    cases += [("RETDL 0", [0x41, 0]), ("RETDL 255", [0x41, 0xFF]),
              ("CALLF 0", [0xF0, 0]), ("CALLF 2080", [0xF8, 0x20]), ("CALLF 4095", [0xFF, 0xFF])]
    for number in (0, 7, -1, -32768, 65535):
        cases.append((f"LDCW {number}", word(number).push_syllables()))
        cases.append((f"DW {number}", value_bytes(word(number))))
    for number in (0, 0x12345678, -1, -2**31, 2**32 - 1):
        cases.append((f"LDCL {number}", double_word(number).push_syllables()))
        cases.append((f"DL {number}", value_bytes(double_word(number))))
    far = "#addr at(0x12345)\nx: NOP"
    for name, expected in (("LDCW &x", [0xC0, 0x23, 0x45]), ("LDCL &x", [0xC1, 0x23, 0x45, 0, 1]),
                           ("DW &x", [0x23, 0x45]), ("DL &x", [0x23, 0x45, 0, 1])):
        cases.append((f"{name}\n{far}", expected + [0] * (2 * 0x12345 - len(expected)) + [0xE0]))
    return cases


def float_cases():
    generator = random.Random(200)
    texts = ["0", "-0", "1", "+1.5", ".5", "5.", "-3.25e-3", "1E3", "0.1", "1e-45", "7e-46", "1.17549435e-38",
             "1.1754943e-38", "3.4028235e38", "16777217", "16777219", "9007199254740993", "5e-324", "2.4e-324",
             "2.2250738585072011e-308", "1.7976931348623157e308", "0.0000000000000000000000000000000000000001"]
    for _ in range(FLOATS_PER_FORMAT):
        digits = str(generator.randrange(10 ** generator.randrange(1, 25)))
        point = generator.randrange(len(digits) + 1)
        text = (digits[:point] + "." + digits[point:]) + f"e{generator.randrange(-330, 310)}"
        texts.append(generator.choice(("", "-")) + text)
        texts.append(f"{generator.uniform(-1e6, 1e6)!r}")
        texts.append(f"{digits[:9]}e{generator.randrange(-50, 30)}")
    cases = []
    for text in texts:
        exact = fractions.Fraction(text.rstrip(".") if text.endswith(".") else text)
        number = float(text)
        negative = text.startswith("-")
        # Fraction to float32 goes through no double: round the exact value ourselves.
        if abs(exact) < fractions.Fraction(2) ** 128 - fractions.Fraction(2) ** 103:
            cases.append((f'LDCSF "{text}"', float32_exact(abs(exact), negative).push_syllables()))
        if not math.isinf(number):
            cases.append((f'LDCDF "{text}"', float64(number).push_syllables()))
        if exact == 0:
            value = float80(number)
        else:
            value = float80_from_fraction(abs(exact), negative)
        cases.append((f'LDCEF "{text}"', value.push_syllables()))
    for text in ("3.6e-4951", "1e-4940", "1.18973149535723176502e4932", "3.3621031431120935063e-4932"):
        cases.append((f'LDCEF "{text}"', float80_from_fraction(fractions.Fraction(text), False).push_syllables()))
    cases += [("LDCSF bits 0x7fc00000", float32_from_bits(0x7FC00000).push_syllables()),
              ("LDCDF bits 0x7ff0000000000000", float64(math.inf).push_syllables()),
              ("LDCEF bits 0x7fff8000000000000000", float80(math.inf).push_syllables()),
              ('DSF "1.5"', value_bytes(float32(1.5))), ('DDF "-0.1"', value_bytes(float64(-0.1))),
              ('DEF "1e10"', value_bytes(float80(1e10)))]
    return cases


def slice_and_text_cases():
    generator = random.Random(201)
    cases = []

    # DCS: the text, up to a whole word. The second item is what a program would write in quotes.
    texts = [(text, text) for text in ("", "a", "ab", "hello", "a;b, c", "\u00e9", "a\u20ac", " ", "x" * 3001)]
    texts += [("\0", "\\0"), ("\0\0", "\\0\\0"), ("\0a", "\\0a"), ("a\n", "a\\n"), ('"', "\\x22"), ("\\", "\\\\")]
    for text, quoted in texts:
        data = text.encode()
        data += b"\0" * (len(data) % 2)
        cases.append((f'DCS "{quoted}"\nNOP', data + b"\xE0"))  # nothing between the words
        cases.append((f'TEXT = "{quoted}"\nDCSL &text, string_length(TEXT)\ntext: DCS TEXT',
                      bytes([0, 3, 0, 0]) + len(text.encode()).to_bytes(2, "big") + data))

    # DPS: digits, sign (C or D, plus for zero), 0 up to a whole word
    numbers = [("0", 0), ("-0", 0), ("-0", 3), ("+7", 1), ("0123", 3), ("-000", 1)]
    for length in range(1, 32):
        number = generator.randrange(10 ** generator.randrange(1, length + 1))
        numbers += [("9" * length, length), (f"-{number}", length), (f"+{number}", length), (str(number), length)]
    for text, length in numbers:
        number = int(text)
        digits = str(abs(number)).zfill(length) if length else ""
        packed = digits + ("D" if number < 0 else "C")
        packed += "0" * (-len(packed) % 4)
        cases.append((f'DPS "{text}", {length}\nNOP', bytes.fromhex(packed) + b"\xE0"))

    # DCSL and DPSL: addresses are in syllables, so an odd one is in the second half of a word
    for syllable in (0, 1, 0x1FFFE, 0x1FFFF, 0x20000, 2 * 0x12345, 2 * 0x12345 + 1, 0x1FFFFFF):
        address, odd = divmod(syllable, 2)
        for length in (0, 1, 31, 32, 65535):
            words = [address & 0xFFFF, odd << 9 | address >> 16, length]
            cases.append((f"DCSL &{syllable}, {length}", value_bytes(Value(5, words))))
            if length <= 31:
                words = [address & 0xFFFF, length << 10 | 2 * odd << 8 | address >> 16]
                cases.append((f"DPSL &{syllable}, {length}", value_bytes(Value(6, words))))
    cases.append(("DCSL &at(0x12345), 5", value_bytes(Value(5, [0x2345, 1, 5]))))
    cases.append(("DCSL &x+1, 2\nx: NOP", value_bytes(Value(5, [3, 0x200, 2])) + [0xE0]))
    cases.append(('LDCW "*"', [0xC0, 0, 0x2A]))
    return cases


# The slices made by DCSL and DPSL, used by the instructions; the data is at word address 0040.
SLICE_PROGRAM = """
    LDCS [field]
    LDCS [name_slice]
    LDCW "*"
    MOVCRP
    DLT
    LDCS [inside]
    LDCW "-"
    FILL
    DLT
    LDPS [sum]
    LDPS [amount]
    ADD
    HLT
NAME = "bob"
#addr at(0x20)
field:      DCSL &buffer, 6
name_slice: DCSL &name, $strlen(NAME)
inside:     DCSL &buffer+1, 2
sum:        DPSL &total, 5
amount:     DPSL &change, 3
#addr at(0x40)
buffer:     DCS "zzzzzz"
name:       DCS NAME
total:      DPS "1000", 5
change:     DPS "-001", 3
"""
SLICE_PROGRAM_RESULT = b"*--bob" + b"bob\0" + bytes.fromhex("00999C00") + bytes.fromhex("001D")


def float32_exact(value, negative):
    if value == 0:
        return float32(-0.0 if negative else 0.0)
    exponent = value.numerator.bit_length() - value.denominator.bit_length()
    if fractions.Fraction(2) ** exponent > value:
        exponent -= 1
    exponent = max(exponent, -126)
    significand = round(value / fractions.Fraction(2) ** (exponent - 23))
    return float32_from_bits((negative << 31) | (((exponent + 126) << 23) + significand))


ERROR_CASES = [
    ("LDCW 65536", "out of range"), ("LDCW -32769", "out of range"), ("LDCL 0x100000000", "out of range"),
    ("RETDL 256", "out of range"), ("CALLF 4096", "out of range"), ("LDW FP+16384", "displacement out of range"),
    ("ST IX-16385", "displacement out of range"), ("ST (FP+16384)+1", "displacement out of range"),
    ("LDW (FP+1)-16385", "displacement out of range"), ("LDA SP+16384", "displacement out of range"),
    ("ST SP+4", "no match"), ("LDW SP", "no match"), ("BR x\n#res 16384\nx:", "branch target out of range"),
    ("SOBGTR FP+3, x\n#res 16384\nx:", "branch target out of range"),
    ("NOP\nx: LDCW &x", "not word-aligned"), ("NOP\nx: LDW [x]", "not word-aligned"),
    ("NOP\nDW 1", "not word-aligned"), ("LDX FP+3", "no match"), ("LD.W FP+3", "no match"), ("FOO", "no match"),
    ("LDCSF 1", "invalid floating-point"), ('LDCSF ""', "invalid floating-point"),
    ('LDCDF "abc"', "invalid floating-point"), ('LDCDF "1.2.3"', "invalid floating-point"),
    ('LDCDF "1e"', "invalid floating-point"), ('LDCDF "."', "invalid floating-point"),
    ('LDCDF "--1"', "invalid floating-point"), ('LDCDF "1e5x"', "invalid floating-point"),
    ('NOP\nDCS "a"', "not word-aligned"), ('NOP\nDPS "1", 1', "not word-aligned"),
    ("NOP\nDCSL &0, 1", "not word-aligned"), ("NOP\nDPSL &0, 1", "not word-aligned"),
    ('DPS "1234", 3', "too many digits"), ('DPS "1", 0', "too many digits"), ('DPS "1", 32', "out of range"),
    ('DPS "", 3', "invalid decimal number"), ('DPS "-", 3', "invalid decimal number"),
    ('DPS "--1", 3', "invalid decimal number"), ('DPS "1.5", 3', "invalid decimal number"),
    ('DPS "1A", 3', "invalid decimal number"), ('DPS " 1", 3', "invalid decimal number"),
    ("DPS 49, 5", "indefinite size"), ("DCS 49", "indefinite size"),  # not in quotes
    ("DCSL &0, 65536", "out of range"), ("DCSL &0, -1", "out of range"), ("DPSL &0, 32", "out of range"),
    ("DCSL &0x2000000, 1", "address out of range"), ("DPSL &-1, 1", "address out of range"),
    ('LDCSF "3.4028236e38"', "too large"), ('LDCDF "1.8e308"', "too large"), ('LDCEF "1.2e4932"', "too large"),
]


def assemble(customasm, source_file, output_file, definition=None):
    """Assemble a file: the bytes (None if it was rejected) and what customasm printed."""
    sources = [str(definition)] if definition else []
    completed = subprocess.run([customasm, *sources, str(source_file), "-q", "--color=off", "-f", "binary",
                                "-o", str(output_file)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if completed.returncode != 0 or not output_file.exists():
        return None, completed.stdout
    return output_file.read_bytes(), completed.stdout


def main():
    binary = binary_from_arguments()
    customasm = os.environ.get("CUSTOMASM") or shutil.which("customasm")
    if customasm is None:
        print("assembler: skipped (customasm not found; set CUSTOMASM or see README.md)")
        return 0

    report = Report("assembler")
    with tempfile.TemporaryDirectory() as directory:
        directory = pathlib.Path(directory)
        accepted = {}  # source -> its valid encodings
        for source, expected in instruction_cases() + float_cases() + slice_and_text_cases():
            accepted.setdefault(source, []).append(bytes(expected))
        cases = list(accepted.items())

        def run(indexed_source):
            index, source = indexed_source
            source_file = directory / f"{index}.asm"
            source_file.write_text(source + "\n")
            return assemble(customasm, source_file, directory / f"{index}.bin", DEFINITION)

        sources = [source for source, _ in cases] + [source for source, _ in ERROR_CASES]
        with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
            results = list(pool.map(run, enumerate(sources)))
        for (source, expected), (got, output) in zip(cases, results):
            report.check(repr(source), got in expected,
                         f"got {got[:16].hex(' ') if got else output[:300]}, want {expected[0][:16].hex(' ')}")
        for (source, text), (got, output) in zip(ERROR_CASES, results[len(cases):]):
            report.check(repr(source), got is None and text in output, f"expected {text!r}, got {got} {output[-300:]}")

        # The examples: the same words as the .ini files, and the same results when run
        for name, stack, expected in (("fib", 0xFFFE, double_word(46368)), ("collatz", 0xFFFF, word(111))):
            image_file = directory / f"{name}.bin"
            image, output = assemble(customasm, ROOT / "examples" / f"{name}.asm", image_file)
            image = image or b""
            image += b"\0" * (len(image) % 2)
            for line in (ROOT / "examples" / f"{name}.ini").read_text().splitlines():
                parts = line.split()
                if parts[:1] == ["d"]:
                    address = 2 * int(parts[1], 16)
                    got = image[address:address + 2]
                    report.check(f"{name}.asm at {parts[1]}", got == int(parts[2], 16).to_bytes(2, "big"),
                                 f"got {got.hex()}, want {parts[2]} {output[:300]}")
            result = run_commands(binary, [f"loadb {image_file}", f"go 0x{PROGRAM_ADDRESS:X}", f"e 0x{stack:X}-0xFFFF"])
            got = result.words(stack, 0xFFFF)
            report.check(f"running {name}.asm", got == expected.memory_image(), describe_image(got))

        for name, text in (("hello", "Hello World\n"), ("hello_irq", "Hello, world!\n"),
                           ("append", "Hello, ACR 200!\n"), ("split", "The\nquick\nbrown\nfox\njumps\n")):
            image_file = directory / f"{name}.bin"
            _, output = assemble(customasm, ROOT / "examples" / f"{name}.asm", image_file)
            # Twice: the program must not depend on what the first run left in memory.
            result = run_commands(binary, [f"loadb {image_file}", "run 0x100", "run 0x100", "e sp", "show tty0"])
            report.check(f"running {name}.asm", result.text.count(text) == 2 and result.trap is None
                         and result.registers.get("sp") == 0  # print removed its arguments
                         and "output: transmit ready yes, characters dropped 0" in result.text,
                         f"{output[:300]} {result.text[-300:]}")

        source_file = directory / "slices.asm"
        source_file.write_text(SLICE_PROGRAM)
        image_file = directory / "slices.bin"
        _, output = assemble(customasm, source_file, image_file, DEFINITION)
        last = 0x40 + len(SLICE_PROGRAM_RESULT) // 2 - 1
        result = run_commands(binary, [f"loadb {image_file}", "go 0", f"e 0x40-0x{last:X}"])
        got = b"".join(value.to_bytes(2, "big") for value, _ in result.words(0x40, last))
        report.check("running a program with slices", got == SLICE_PROGRAM_RESULT and result.trap is None,
                     f"got {got}, {output[:300]} {result.text[-300:]}")

        # PC-relative loads in the emulator, from either syllable, near and far, both ways
        for start in ("", "NOP\n"):
            for distance in (0, 40, 126, 128, 130, 1000):
                for source in (f"{start}LDW [x]\nHLT\n#align 16\n#res {distance}\nx: DW 0x1234",
                               f"BR code\n#align 16\nx: DW 0x1234\n#res {distance}\ncode: {start}LDW [x]\nHLT"):
                    source_file = directory / "pc_relative.asm"
                    source_file.write_text(source + "\n")
                    image_file = directory / "pc_relative.bin"
                    _, output = assemble(customasm, source_file, image_file, DEFINITION)
                    result = run_commands(binary, [f"loadb {image_file}", "go 0", "e 0xFFFF"])
                    got = result.words(0xFFFF, 0xFFFF)
                    report.check(f"running {source!r}", got == [(0x1234, TAG_WORD)], describe_image(got) + output[:300])
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
