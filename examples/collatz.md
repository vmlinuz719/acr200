# Example: Collatz steps

A procedure that takes an unsigned word *n* and returns, as a word, how many
times the Collatz function

    f(n) = n / 2       if n is even
           3n + 1      if n is odd

must be applied to reach 1. It follows the
[calling convention](../docs/ARCHITECTURE.md#calling-convention). To run it in
the emulator:

    ./acr200 examples/collatz.ini

which computes the count for 27: 111 (`6F`).

## The procedure

On entry FP points at the activation record, *n* is at FP+3 and the
caller's reserved result slot is at FP+4. The procedure counts straight
into the result slot, and keeps *n* on the stack as an unsigned double
word, because the values on the way can be much larger than *n*: from
60975 the sequence climbs to 593,279,152 (`235CB8B0`).

Each pass of the loop starts by halving *n* with LSHL by −1. That one
instruction does three jobs:

- its result *h* = *n* / 2 (rounded down) is the next value when *n* is
  even;
- C receives the bit shifted out, so it tells whether *n* was odd;
- Z is set when *h* is 0, which means *n* was 1 (or 0): the procedure is
  done.

When *n* is odd, 3*n* + 1 is always even, so the next step is always a
halving. The procedure takes both steps at once, using (3*n* + 1) / 2 =
3*h* + 2 (because *n* = 2*h* + 1), and counts two.

The count is incremented with AOBLEQ, whose branch is taken only when the
counter is still at or below 0. The count is never below 1 by then, so with
a branch distance of 0 AOBLEQ is a 3-byte "add 1 to a word in the frame".

```
offset  bytes            instruction                  stack (top first)
   0    20 03            LD.W  FP+3        ; n        [n]
   2    CB               CVTLU             ; unsigned double word
   3    D0               LDZW
   4    04 04            ST    FP+4        ; count = 0, in the result slot
loop:                                                 [n]
   6    D0               LDZW
   7    83               DEC               ; -1       [-1, n]
   8    95               LSHL              ; h = n / 2, C = n & 1, Z if h = 0
   9    52 10            BEQL  done        ; +16: n was 1
  11    58 09            BLSSU even        ; +9: C clear, n was even
                                           ; n odd: (3n + 1) / 2 = 3h + 2
  13    80               CPY                          [h, h]
  14    80               CPY                          [h, h, h]
  15    8A               ADD                          [2h, h]
  16    8A               ADD                          [3h]
  17    82               INC
  18    82               INC                          [3h + 2]
  19    5F 04 00         AOBLEQ FP+4, +0   ; count + 1 for the 3n + 1 step
even:
  22    5F 04 00         AOBLEQ FP+4, +0   ; count + 1 for the halving
  25    50 6B            BR    loop        ; -21
done:
  27    41 00            RETDL 0           ; return, removing the 1 argument word
```

The procedure is 29 bytes, with a 21-byte loop. LDZW followed by DEC makes
the shift amount −1 in 2 bytes, where LDCW takes 3. CVTLU zero-extends the
argument, so *n* from 8000 to FFFF is taken as unsigned. Halving with LSHL
rather than ASHL keeps it unsigned too.

## Code density

The same procedure (a 16-bit *n*, a 32-bit working value and a 16-bit
count) compiled for x86-64, compared in bytes:

| Version | Procedure | Loop |
|---|---|---|
| ACR 200 (this example) | 29 | 21 |
| x86-64, gcc 16 `-Os` | 32 | 26 |

gcc computes both 3*n* + 1 and *n* / 2 on every pass and picks one with a
conditional move. The x86-64 version gets *n* in a register and keeps
everything there; the ACR 200 version reads its argument from the frame
and counts in memory.

## Calling it

With the procedure at `00:0300`:

```
D0         LDZW          ; reserve the word result
C0 00 1B   LDCW 27       ; n
C0 03 00   LDCW 0300     ; the procedure's address
42         CALLS
           ; the count is now on top of the stack, as a word
```

## Limits

- For every *n* from 1 to 65535 the sequence reaches 1 within 339 steps
  (the longest is from 52527), so the count fits a word, and the largest
  value on the way, 593,279,152, fits a double word.
- For *n* = 0 (which never reaches 1) and *n* = 1 the result is 0.

The procedure was checked in the emulator for every *n* from 0 to 65535
(`tests/test_collatz.py`).
