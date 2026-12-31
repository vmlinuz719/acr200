; ACR 200 instruction set for customasm (https://github.com/hlorenzi/customasm).
; Needs customasm 0.14 or later. The syntax is described in README.md.
;
; customasm counts addresses in syllables (bytes): a label's value is twice
; its word address, plus 1 in the second syllable of a word. The operands that
; need a word address, [label] and &label, do the conversion.

#once

#bankdef acr200
{
    #bits 8
    #outp 0
    #size 0x200000      ; the 20-bit physical address space, in syllables
}

; ---- Addresses ----------------------------------------------------------------

; The syllable address of a word address, for #addr: "#addr at(0x300)".
#fn at(word_address) => word_address * 2

; The word address of a word-aligned label.
#fn word(address) =>
{
    $assert(address % 2 == 0, "address is not word-aligned (use #align 16)")
    address / 2
}

; ---- Displacements --------------------------------------------------------------

#fn fits_short(d) => d >= -64 && d <= 63
#fn fits_long(d) => d >= -16384 && d <= 16383

; One syllable if the value fits in 7 bits, otherwise two.
#subruledef displacement
{
    {d} =>
    {
        $assert(fits_short(d))
        0b0 @ d`7
    }
    {d} =>
    {
        $assert(!fits_short(d))
        $assert(fits_long(d), "displacement out of range")
        0b1 @ d`15
    }
}

; What follows FP, SP, IX or (FP+4): nothing, "+4" or "-4". A minus sign is part of
; the expression, so "FP-4+1" is FP-3.
#subruledef offset
{
    +{d: displacement} => d
    {d: displacement} => d
}

; A branch target, for a branch with a one-syllable opcode. The displacement
; counts from the end of the branch.
#subruledef target
{
    {address} =>
    {
        $assert(fits_short(address - $ - 2))
        0b0 @ (address - $ - 2)`7
    }
    {address} =>
    {
        $assert(!fits_short(address - $ - 2))
        $assert(fits_long(address - $ - 3), "branch target out of range")
        0b1 @ (address - $ - 3)`15
    }
}

; A PC-relative operand: words from the word holding the next instruction.
#subruledef pc_relative
{
    {address} =>
    {
        $assert(fits_short(word(address) - ($ + 2) / 2))
        0b0 @ (word(address) - ($ + 2) / 2)`7
    }
    {address} =>
    {
        $assert(!fits_short(word(address) - ($ + 2) / 2))
        $assert(fits_long(word(address) - ($ + 3) / 2), "PC-relative operand out of range")
        0b1 @ (word(address) - ($ + 3) / 2)`15
    }
}

; ---- Constants --------------------------------------------------------------------

; Multi-word values are stored least significant word first.
#fn words2(v) => v[15:0] @ v[31:16]
#fn words4(v) => words2(v[31:0]) @ words2(v[63:32])
#fn words5(v) => words4(v[63:0]) @ v[79:64]

; Decimal to binary floating point, correctly rounded (to nearest, ties to
; even). customasm has no floats, so this works on the text of the number with
; exact integers. Its functions can only nest 25 deep, so everything that
; would be a loop splits its work in half instead.

#fn char(s, i) => (s >> (8 * ($strlen(s) - 1 - i))) & 0xff

; The first position from `from` up to `to` holding character c (either case),
; or `to` if there is none.
#fn find(s, c, from, to) =>
    to <= from ? to :
    to - from == 1 ? ((char(s, from) | 0x20) == (c | 0x20) ? from : to) :
    find_right(s, c, from, (from + to) / 2, to, find(s, c, from, (from + to) / 2))
#fn find_right(s, c, from, middle, to, found) => found < middle ? found : find(s, c, middle, to)

#fn power(base, n) => n == 0 ? 1 : (n % 2 == 0 ? 1 : base) * square(power(base, n / 2))
#fn square(x) => x * x

; The decimal number in positions `from` up to `to`; 0 if there are none.
#fn digit(c) =>
{
    $assert(c >= 0x30 && c <= 0x39, "invalid floating-point number")
    c - 0x30
}
#fn digits(s, from, to) =>
    to <= from ? 0 :
    to - from == 1 ? digit(char(s, from)) :
    digits(s, from, (from + to) / 2) * power(10, to - (from + to) / 2) + digits(s, (from + to) / 2, to)

#fn is_sign(c) => c == 0x2b || c == 0x2d
#fn skip_sign(s, i) => i < $strlen(s) ? (is_sign(char(s, i)) ? i + 1 : i) : i
#fn signed_digits(s, from) =>
    (char(s, from) == 0x2d ? -1 : 1) * digits(s, skip_sign(s, from), $strlen(s))

; The number of bits in x, which has at most 2 * step bits.
#fn bit_length(x, step) =>
    step == 0 ? (x == 0 ? 0 : 1) :
    (x >> step) != 0 ? step + bit_length(x >> step, step / 2) : bit_length(x, step / 2)

#fn shift_left(x, n) => n > 0 ? x << n : x
#fn maximum(a, b) => a > b ? a : b

; numerator / denominator rounded to an integer.
#fn round_ratio(numerator, denominator) =>
{
    quotient = numerator / denominator
    twice_rest = 2 * (numerator - quotient * denominator)
    quotient + (twice_rest > denominator || (twice_rest == denominator && quotient % 2 == 1) ? 1 : 0)
}

; The exponent e with 2^e <= numerator / denominator < 2^(e + 1).
#fn binary_exponent(numerator, denominator) =>
{
    e = bit_length(numerator, 32768) - bit_length(denominator, 32768)
    shift_left(numerator, -e) < shift_left(denominator, e) ? e - 1 : e
}

; A positive ratio as biased exponent and fraction, for a format with
; `precision` significant bits (counting the integer bit) and smallest normal
; exponent `minimum`. The integer bit is added into the exponent field, so
; rounding up to the next power of 2 and denormals need no special care.
#fn encode_ratio(numerator, denominator, precision, minimum) =>
{
    exponent = maximum(binary_exponent(numerator, denominator), minimum)
    shift = precision - 1 - exponent
    significand = round_ratio(shift_left(numerator, shift), shift_left(denominator, -shift))
    ((exponent - minimum) << (precision - 1)) + significand
}

; The text of a number as an IEEE magnitude, without its sign.
#fn encode_magnitude(s, precision, minimum) =>
{
    first = skip_sign(s, 0)
    e = find(s, 0x65, first, $strlen(s))
    point = find(s, 0x2e, first, e)
    fraction_digits = point < e ? e - point - 1 : 0
    $assert(point - first + fraction_digits > 0, "invalid floating-point number")
    $assert(e == $strlen(s) || skip_sign(s, e + 1) < $strlen(s), "invalid floating-point number")
    mantissa = digits(s, first, point) * power(10, fraction_digits) + digits(s, point + 1, e)
    scale = (e < $strlen(s) ? signed_digits(s, e + 1) : 0) - fraction_digits
    $assert(scale >= -6000 && scale <= 6000, "floating-point exponent out of range")
    mantissa == 0 ? 0 : encode_ratio(
        mantissa * power(10, maximum(scale, 0)), power(10, maximum(-scale, 0)), precision, minimum)
}
#fn sign_bit(s) => char(s, 0) == 0x2d ? 1 : 0

#fn float32(s) =>
{
    magnitude = encode_magnitude(s, 24, -126)
    $assert(magnitude < 0x7f800000, "number too large for float32")
    sign_bit(s)`1 @ magnitude`31
}
#fn float64(s) =>
{
    magnitude = encode_magnitude(s, 53, -1022)
    $assert(magnitude < 0x7ff0000000000000, "number too large for float64")
    sign_bit(s)`1 @ magnitude`63
}

; float80 stores the integer bit. In `magnitude` that bit is added into the
; exponent field above 63 fraction bits; it is 1 unless the field is 0.
#fn float80(s) =>
{
    magnitude = encode_magnitude(s, 64, -16382)
    $assert(magnitude < (0x7fff << 63), "number too large for float80")
    exponent = magnitude >> 63
    sign_bit(s)`1 @ exponent`15 @ (exponent == 0 ? 0 : 1)`1 @ magnitude`63
}

; Constant operands. Float constants are quoted decimal text, or "bits" and the
; bit pattern (for infinities and NaNs).
#subruledef word_constant
{
    {v: i16} => v
    &{address} => word(address)`16
}
#subruledef double_word_constant
{
    {v: i32} => words2(v)
    &{address} => words2(word(address)`32)
}
#subruledef float32_constant
{
    {s} => words2(float32(s))
    bits {v: u32} => words2(v)
}
#subruledef float64_constant
{
    {s} => words4(float64(s))
    bits {v: u64} => words4(v)
}
#subruledef float80_constant
{
    {s} => words5(float80(s))
    bits {v: u80} => words5(v)
}

; ---- Instructions -------------------------------------------------------------------

; The type letters that follow LD: LDW, LDL, LDSF, ...
#subruledef type
{
    W  => 0b000         ; word
    L  => 0b001         ; double word
    SF => 0b010         ; float32
    DF => 0b011         ; float64
    EF => 0b100         ; float80
    CS => 0b101         ; character slice
    PS => 0b110         ; packed BCD slice
}

#ruledef instructions
{
    HLT   => 0x00
    RET   => 0x40
    CALLS => 0x42
    JMP   => 0x43
    MKCS  => 0x60
    MKPS  => 0x61
    MOVC  => 0x62
    MOVCL => 0x63
    MOVCLP => 0x64
    MOVCR => 0x65
    MOVCRP => 0x66
    FILL  => 0x67
    GETC  => 0x68
    PUTC  => 0x69
    TAKE  => 0x6a
    DROP  => 0x6b
    SCAN  => 0x6c
    SEEK  => 0x6d
    CPY   => 0x80
    DLT   => 0x81
    INC   => 0x82
    DEC   => 0x83
    COM   => 0x84
    NEG   => 0x85
    TST   => 0x86
    CPYP  => 0x87
    DLTP  => 0x88
    SWP   => 0x89
    ADD   => 0x8a
    SUB   => 0x8b
    AND   => 0x8c
    OR    => 0x8d
    XOR   => 0x8e
    CMP   => 0x8f
    MUL   => 0x90
    FMAD  => 0x91
    DIV   => 0x92
    RMD   => 0x93
    ASHL  => 0x94
    LSHL  => 0x95
    ROTL  => 0x96
    ROTLC => 0x97
    POPMC   => 0x98
    PSHMC   => 0x99
    ORMC    => 0x9a
    ANDMC   => 0x9b
    POPSW => 0x9c
    PSHSW => 0x9d
    ORSW  => 0x9e
    ANDSW => 0x9f
    ADDS  => 0xa0
    POPX  => 0xa2
    POPXS => 0xa3
    PSHX  => 0xa4
    PSHXL => 0xa5
    PSHXS => 0xa6
    FLSHPG => 0xa7
    POPPD   => 0xa8
    POPCGT  => 0xa9
    POPISP  => 0xaa
    POPISPS => 0xab
    PSHPD   => 0xac
    PSHCGT  => 0xad
    PSHISPL => 0xae
    PSHISPS => 0xaf
    SPLTR => 0xc5
    MKR   => 0xc6
    MKIR  => 0xc7
    CVTW  => 0xc8
    CVTWU => 0xc9
    CVTL  => 0xca
    CVTLU => 0xcb
    CVTSF => 0xcc
    CVTDF => 0xcd
    CVTEF => 0xce
    CVTD  => 0xcf
    LDZW  => 0xd0
    LDZL  => 0xd1
    LDZSF => 0xd2
    LDZDF => 0xd3
    LDZEF => 0xd4
    NOP   => 0xe0

    BR    {t: target} => 0x50 @ t
    BEQL  {t: target} => 0x52 @ t
    BNEQ  {t: target} => 0x53 @ t
    BLSS  {t: target} => 0x54 @ t
    BGEQ  {t: target} => 0x55 @ t
    BLEQ  {t: target} => 0x56 @ t
    BGTR  {t: target} => 0x57 @ t
    BLSSU {t: target} => 0x58 @ t
    BGEQU {t: target} => 0x59 @ t
    BLEQU {t: target} => 0x5a @ t
    BGTRU {t: target} => 0x5b @ t
    BVS   {t: target} => 0x5c @ t
    BVC   {t: target} => 0x5d @ t

    ; (IX)+  at IX, then IX moves past the value    FP+d  frame
    ; IX[TOS]  IX plus a popped index               (FP+a)+b  b words past the pointer at FP+a
    ; (TOS)  through a popped pointer               IX+d  index
    ;                                               [label]  PC-relative
    ST (IX)+ => 0x01
    ST IX[TOS] => 0x02
    ST (TOS) => 0x03
    ST FP => 0x04 @ 0x00
    ST FP{d: offset} => 0x04 @ d
    ST (FP) => 0x05 @ 0x00 @ 0x00
    ST (FP{a: offset}) => 0x05 @ a @ 0x00
    ST (FP){b: offset} => 0x05 @ 0x00 @ b
    ST (FP{a: offset}){b: offset} => 0x05 @ a @ b
    ST IX => 0x06 @ 0x00
    ST IX{d: offset} => 0x06 @ d
    ST [{p: pc_relative}] => 0x07 @ p

    LD{t: type} (IX)+ => 0b00001 @ t
    LD{t: type} IX[TOS] => 0b00010 @ t
    LD{t: type} (TOS) => 0b00011 @ t
    LD{t: type} FP => 0b00100 @ t @ 0x00
    LD{t: type} FP{d: offset} => 0b00100 @ t @ d
    LD{t: type} (FP) => 0b00101 @ t @ 0x00 @ 0x00
    LD{t: type} (FP{a: offset}) => 0b00101 @ t @ a @ 0x00
    LD{t: type} (FP){b: offset} => 0b00101 @ t @ 0x00 @ b
    LD{t: type} (FP{a: offset}){b: offset} => 0b00101 @ t @ a @ b
    LD{t: type} IX => 0b00110 @ t @ 0x00
    LD{t: type} IX{d: offset} => 0b00110 @ t @ d
    LD{t: type} [{p: pc_relative}] => 0b00111 @ t @ p

    ; LDA does not move IX, and does not scale the index. Only LDA has SP+d.
    LDA SP => 0x48 @ 0x00
    LDA SP{d: offset} => 0x48 @ d
    LDA (IX) => 0x49
    LDA IX[TOS] => 0x4a
    LDA (TOS) => 0x4b
    LDA FP => 0x4c @ 0x00
    LDA FP{d: offset} => 0x4c @ d
    LDA (FP) => 0x4d @ 0x00 @ 0x00
    LDA (FP{a: offset}) => 0x4d @ a @ 0x00
    LDA (FP){b: offset} => 0x4d @ 0x00 @ b
    LDA (FP{a: offset}){b: offset} => 0x4d @ a @ b
    LDA IX => 0x4e @ 0x00
    LDA IX{d: offset} => 0x4e @ d
    LDA [{p: pc_relative}] => 0x4f @ p

    SOBGTR FP, {address} =>
    {
        distance = address - $ - 2 - 1
        $assert(fits_short(distance))
        0x5e @ 0x00 @ 0b0 @ distance`7
    }
    SOBGTR FP, {address} =>
    {
        distance = address - $ - 2 - 1
        $assert(!fits_short(distance))
        $assert(fits_long(distance - 1), "branch target out of range")
        0x5e @ 0x00 @ 0b1 @ (distance - 1)`15
    }
    SOBGTR FP{d: offset}, {address} =>
    {
        distance = address - $ - 2 - $sizeof(d) / 8
        $assert(fits_short(distance))
        0x5e @ d @ 0b0 @ distance`7
    }
    SOBGTR FP{d: offset}, {address} =>
    {
        distance = address - $ - 2 - $sizeof(d) / 8
        $assert(!fits_short(distance))
        $assert(fits_long(distance - 1), "branch target out of range")
        0x5e @ d @ 0b1 @ (distance - 1)`15
    }
    AOBLEQ FP, {address} =>
    {
        distance = address - $ - 2 - 1
        $assert(fits_short(distance))
        0x5f @ 0x00 @ 0b0 @ distance`7
    }
    AOBLEQ FP, {address} =>
    {
        distance = address - $ - 2 - 1
        $assert(!fits_short(distance))
        $assert(fits_long(distance - 1), "branch target out of range")
        0x5f @ 0x00 @ 0b1 @ (distance - 1)`15
    }
    AOBLEQ FP{d: offset}, {address} =>
    {
        distance = address - $ - 2 - $sizeof(d) / 8
        $assert(fits_short(distance))
        0x5f @ d @ 0b0 @ distance`7
    }
    AOBLEQ FP{d: offset}, {address} =>
    {
        distance = address - $ - 2 - $sizeof(d) / 8
        $assert(!fits_short(distance))
        $assert(fits_long(distance - 1), "branch target out of range")
        0x5f @ d @ 0b1 @ (distance - 1)`15
    }

    RETDL {n: u8} => 0x41 @ n
    CALLF {gate: u12} => 0xf @ gate
    ADDSD {d: displacement} => 0xa1 @ d

    LDCW {v: word_constant} => 0xc0 @ v
    LDCL {v: double_word_constant} => 0xc1 @ v
    LDCSF {v: float32_constant} => 0xc2 @ v
    LDCDF {v: float64_constant} => 0xc3 @ v
    LDCEF {v: float80_constant} => 0xc4 @ v
}

; ---- Data -------------------------------------------------------------------------------

; Constants in memory. They must be word-aligned.
#fn aligned(address) => address % 2 == 0

; The bytes in a string: $strlen, but 0 for "", for which $strlen gives 1. The
; concatenation is an error for a number like 49, which would otherwise pass for
; the character "1".
#fn string_length(s) => $strlen(0x01 @ s) - 1

; The decimal digits in positions `from` up to `to` of a text as packed BCD.
#fn bcd_digit(c) =>
{
    $assert(c >= 0x30 && c <= 0x39, "invalid decimal number")
    c - 0x30
}
#fn bcd_digits(s, from, to) =>
    to - from == 1 ? bcd_digit(char(s, from)) :
    (bcd_digits(s, from, (from + to) / 2) << (4 * (to - (from + to) / 2))) | bcd_digits(s, (from + to) / 2, to)

; A signed decimal number as `length` BCD digits and the sign nibble, C or D.
; Zero is always plus.
#fn bcd(s, length) =>
{
    first = skip_sign(s, 0)
    $assert(first < string_length(s), "invalid decimal number")
    packed = bcd_digits(s, first, $strlen(s))
    $assert(packed < 1 << (4 * length), "decimal number has too many digits")
    (packed << 4) | (sign_bit(s) == 1 && packed != 0 ? 0xd : 0xc)
}

#ruledef data
{
    DW {v: word_constant} =>
    {
        $assert(aligned($), "data is not word-aligned (use #align 16)")
        v
    }
    DL {v: double_word_constant} =>
    {
        $assert(aligned($), "data is not word-aligned (use #align 16)")
        v
    }
    DSF {v: float32_constant} =>
    {
        $assert(aligned($), "data is not word-aligned (use #align 16)")
        v
    }
    DDF {v: float64_constant} =>
    {
        $assert(aligned($), "data is not word-aligned (use #align 16)")
        v
    }
    DEF {v: float80_constant} =>
    {
        $assert(aligned($), "data is not word-aligned (use #align 16)")
        v
    }

    ; A string, first character in the high byte, with a 0 byte after it if its
    ; length is odd.
    DCS {s} =>
    {
        $assert(aligned($), "data is not word-aligned (use #align 16)")
        length = string_length(s)
        words = (length + 1) / 2
        (s << (8 * (2 * words - length)))`(16 * words)
    }
    ; A packed BCD number of `length` digits, starting at digit 0 of a word, with
    ; 0 digits after the sign up to the end of its last word.
    DPS {s}, {length: u5} =>
    {
        $assert(aligned($), "data is not word-aligned (use #align 16)")
        words = length / 4 + 1
        (bcd(s, length) << (4 * (4 * words - length - 1)))`(16 * words)
    }

    ; Slices, for LDCS and LDPS: the address of the first character or digit, and
    ; the length. An address in the second syllable of a word makes base
    ; character 1 or base digit 2.
    DCSL &{address}, {length: u16} =>
    {
        $assert(aligned($), "data is not word-aligned (use #align 16)")
        $assert(address >= 0 && address < 1 << 25, "address out of range")
        (address / 2)[15:0] @ 0`6 @ (address % 2)`1 @ 0`1 @ (address / 2)[23:16] @ length
    }
    DPSL &{address}, {length: u5} =>
    {
        $assert(aligned($), "data is not word-aligned (use #align 16)")
        $assert(address >= 0 && address < 1 << 25, "address out of range")
        (address / 2)[15:0] @ 0`1 @ length @ (address % 2)`1 @ 0`1 @ (address / 2)[23:16]
    }
}
