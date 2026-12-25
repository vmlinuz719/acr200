"""
Tests the console's loadb (raw binary) and loads (Motorola S-record) commands.

Every case first fills the words it looks at with a known value and tag, so
that it also shows which words a load, or a rejected load, left alone.
"""

import os
import tempfile

from acr200 import *

FILLER = (0xEEEE, TAG_CONTINUATION)
MEMORY_WORDS = 0xFF000  # the largest memory: everything below the I/O page


def s_record(record_type, address, data=b""):
    address_length = {0: 2, 1: 2, 2: 3, 3: 4, 5: 2, 6: 3, 7: 4, 8: 3, 9: 2}[record_type]
    body = address.to_bytes(address_length, "big") + data
    body = bytes([len(body) + 1]) + body
    return f"S{record_type}{body.hex().upper()}{~sum(body) & 0xFF:02X}"


def lines(*records, end="\n"):
    return (end.join(records) + end).encode()


def main():
    binary = binary_from_arguments()
    report = Report("loader")
    cases = []  # (name, command, file contents, arguments, first address, expected words, expected text)

    def binary_case(name, contents, address, first, expected, text):
        cases.append((name, "loadb", contents, f" 0x{address:X}", first, expected, text))

    def record_case(name, contents, first, expected, text):
        cases.append((name, "loads", contents, "", first, expected, text))

    def loaded(*words):
        return [(value, TAG_WORD) for value in words]

    # Raw binary
    binary_case("binary byte order", b"\x12\x34\x56\x78", 0x200, 0x1FF,
                [FILLER] + loaded(0x1234, 0x5678) + [FILLER], "Loaded 2 words at 00200")
    binary_case("binary odd length", b"\x12\x34\x56", 0x200, 0x200,
                loaded(0x1234, 0x5600) + [FILLER], "Loaded 2 words at 00200")
    binary_case("binary empty", b"", 0x200, 0x200, [FILLER], "Loaded 0 words at 00200")
    long_image = bytes(index * 7 & 0xFF for index in range(1501))
    long_words = syllables_to_words(long_image)
    binary_case("binary over several transfers", long_image, 0x200, 0x200,
                loaded(*long_words) + [FILLER], "Loaded 751 words at 00200")
    binary_case("binary up to the end of memory", b"\x12\x34", MEMORY_WORDS - 1, MEMORY_WORDS - 1,
                loaded(0x1234), "Loaded 1 words at FEFFF")
    binary_case("binary past the end of memory", b"\x12\x34" * 600, MEMORY_WORDS - 599, MEMORY_WORDS - 599,
                [FILLER] * 599, "does not fit in memory")

    # S-records
    data = b"\x12\x34\x56\x78"
    words = [FILLER] + loaded(0x1234, 0x5678) + [FILLER]
    for name, data_type, end_type in (("S19", 1, 9), ("S28", 2, 8), ("S37", 3, 7)):
        contents = lines(s_record(0, 0, b"HDR"), s_record(data_type, 0x400, data), s_record(5, 1),
                         s_record(end_type, 0x401))
        record_case(name, contents, 0x1FF, words, "Loaded 4 bytes from 1 data records\nStart address 00:0200.1")
    good = s_record(1, 0x400, data)
    record_case("CR LF, blank lines, lower case, no termination record",
                lines("", good.lower(), "", end="\r\n"), 0x1FF, words, "Loaded 4 bytes")
    record_case("no final newline", good.encode(), 0x1FF, words, "Loaded 4 bytes")
    record_case("a word split between records", lines(s_record(1, 0x400, b"\x12"), s_record(1, 0x401, b"\x34\x56")),
                0x200, loaded(0x1234, 0x56EE) + [FILLER], "Loaded 3 bytes")
    longest = bytes(range(252))
    record_case("the longest S1 record", lines(s_record(1, 0x400, longest)), 0x200,
                loaded(*syllables_to_words(longest)) + [FILLER], "Loaded 252 bytes")
    record_case("S-record above 64K words", lines(s_record(2, 0x40000, data)), 0x20000,
                loaded(0x1234, 0x5678), "Loaded 4 bytes")
    record_case("S-record at the end of memory", lines(s_record(3, 2 * MEMORY_WORDS - 2, b"\x12\x34")),
                MEMORY_WORDS - 1, loaded(0x1234), "Loaded 2 bytes")

    # Files with an error after a good record: nothing may be loaded
    bad_checksum = good[:-1] + ("0" if good[-1] != "0" else "1")
    for name, record, text in (
            ("wrong checksum", bad_checksum, "line 2: wrong checksum"),
            ("record cut short", good[:-2], "line 2: wrong record length"),
            ("odd number of digits", good[:-1], "line 2: wrong record length"),
            ("only a type", "S1", "line 2: wrong record length"),
            ("no room for an address", "S1020000", "line 2: wrong record length"),
            ("record too long", good + "00" * 400, "line 2: wrong record length"),
            ("longer than the line buffer", good + "00" * 2000, "line 2: wrong record length"),
            ("invalid digit", good[:-1] + "G", "line 2: invalid hexadecimal digit"),
            ("reserved type", "S4" + good[2:], "line 2: unsupported record type"),
            ("not a record", "hello", "line 2: not an S-record"),
            ("wrong record count", s_record(5, 2), "line 2: wrong record count"),
            ("past the end of memory", s_record(3, 2 * MEMORY_WORDS - 1, b"\x12\x34"), "line 2: data does not fit"),
            ("address wraps", s_record(3, 0xFFFFFFFF, b"\x12\x34"), "line 2: data does not fit")):
        record_case(name, lines(good, record), 0x1FF, [FILLER] * 4, text)
    record_case("record after the end", lines(good, s_record(9, 0), good), 0x1FF, [FILLER] * 4,
                "line 3: record after the termination record")
    record_case("empty S-record file", b"", 0x1FF, [FILLER] * 4, "no S-records found")

    with tempfile.TemporaryDirectory() as directory:
        command_lists = []
        for index, (_, command, contents, arguments, first, expected, _) in enumerate(cases):
            path = os.path.join(directory, f"case{index}")
            with open(path, "wb") as file:
                file.write(contents)
            last = first + len(expected) - 1
            command_lists.append([f"set memory size=0x{MEMORY_WORDS:X}"]
                                 + deposit_memory_image(first, [FILLER] * len(expected))
                                 + [f"{command} {path}{arguments}", f"e 0x{first:X}-0x{last:X}"])
        missing = os.path.join(directory, "missing")
        command_lists += [[f"loadb {missing}"], [f"loads {missing}"], ["loadb"], ["loads"]]
        results = run_cases(binary, command_lists)

    for (name, _, _, _, first, expected, text), result in zip(cases, results):
        got = result.words(first, first + len(expected) - 1)
        report.check(name, got == expected and text in result.text,
                     f"got {describe_image(got[:8])}, output {result.text[:300]!r}")
    for name, text, result in zip(("missing binary", "missing S-records", "loadb usage", "loads usage"),
                                  ("No such file", "No such file", "Usage: loadb", "Usage: loads"),
                                  results[len(cases):]):
        report.check(name, text in result.text, repr(result.text[:300]))
    return report.finish()


if __name__ == "__main__":
    sys.exit(main())
