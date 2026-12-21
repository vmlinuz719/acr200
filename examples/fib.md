# Example: Fibonacci

A procedure that takes a word *n* and returns the *n*th Fibonacci number as
a double word, following the [calling convention](../docs/ARCHITECTURE.md#calling-convention).
To run it in the emulator:

    ./acr200 examples/fib.ini

which computes fib(24) = 46368 (`B520`).

## The procedure

On entry FP points at the activation record, *n* is at FP+3 and the
caller's reserved result slot is at FP+4. The procedure keeps *a* and *b*
on the stack, top first [*b*, *a*], and counts *n* down in its argument
slot. The update (*a*, *b*) = (*b*, *a* + *b*) is four instructions: CPYP
copies the pair, ADD forms *a* + *b*, SWP brings *b* back on top, and a
stack-relative ST writes *b* over the old *a*. The procedure does not clean
up the stack: RETDL resets SP to FP first.

```
offset  bytes            instruction                  stack (top first)
   0    D1               LDZL             ; a = 0     [a]
   1    C1 00 01 00 00   LDCL 1           ; b = 1     [b, a]
loop:
   6    20 03            LD.W  FP+3       ; n
   8    86               TST
   9    56 0F            BLEQ  done       ; +15: stop when n <= 0
  11    81               CPYP                         [b, a, b, a]
  12    84               ADD                          [a+b, b, a]
  13    83               SWP                          [b, a+b, a]
  14    05 04            ST    SP+4       ; b over a  [a+b, b]
  16    20 03            LD.W  FP+3       ; n
  18    C0 00 01         LDCW  1
  21    85               SUB
  22    04 03            ST    FP+3       ; n = n - 1
  24    50 6C            BR    loop       ; -20
done:                                                 [b, a]
  26    82               DLT                          [a]
  27    04 04            ST    FP+4       ; result slot: FP + 3 + 1 argument word
  29    41 00            RETDL 0          ; return, removing the 1 argument word
```

The procedure is 31 bytes, with a 20-byte loop. Most of the loop is the
counter: testing and decrementing *n* in memory takes 13 of its 20 bytes.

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
