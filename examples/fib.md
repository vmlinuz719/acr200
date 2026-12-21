# Example: Fibonacci

A procedure that takes a word *n* and returns the *n*th Fibonacci number as
a double word, following the [calling convention](../docs/ARCHITECTURE.md#calling-convention).
To run it in the emulator:

    ./acr200 examples/fib.ini

which computes fib(24) = 46368 (`B520`).

## The procedure

On entry FP points at the activation record, *n* is at FP+3 and the
caller's reserved result slot is at FP+4. The procedure keeps two double
word locals, *a* at FP−2 and *b* at FP−4, created by pushing them, and
counts *n* down in its argument slot. It does not clean up its locals:
RETDL resets SP to FP first.

```
offset  bytes            instruction
   0    D1               LDZL             ; a = 0
   1    C1 00 01 00 00   LDCL 1           ; b = 1
loop:
   6    20 03            LD.W  FP+3       ; n
   8    86               TST
   9    56 15            BLEQ  done       ; +21: stop when n <= 0
  11    21 7E            LD.L  FP-2       ; a
  13    21 7C            LD.L  FP-4       ; b
  15    84               ADD              ; a + b
  16    21 7C            LD.L  FP-4       ; b
  18    04 7E            ST    FP-2       ; a = b
  20    04 7C            ST    FP-4       ; b = a + b
  22    20 03            LD.W  FP+3       ; n
  24    C0 00 01         LDCW  1
  27    85               SUB
  28    04 03            ST    FP+3       ; n = n - 1
  30    50 66            BR    loop       ; -26
done:
  32    21 7E            LD.L  FP-2       ; a
  34    04 04            ST    FP+4       ; result slot: FP + 3 + 1 argument word
  36    41 00            RETDL 0          ; return, removing the 1 argument word
```

## Calling it

With the procedure at `00:0300`:

```
D1         LDZL          ; reserve the double word result
C0 00 18   LDCW 24       ; n
C0 03 00   LDCW 0300     ; the procedure's address
42         CALLS
           ; fib(24) is now on top of the stack, as a double word
```

## Limits

- The result is correct for *n* up to 47. fib(47) = 2971215073 only fits
  as an unsigned 32-bit value (the last ADD sets V, but the bits are
  right); beyond that the result wraps.
- For *n* ≤ 0 the result is 0.

The procedure was checked in the emulator for every *n* from 0 to 47.
