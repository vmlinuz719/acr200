# Example: Fibonacci

A procedure that takes a word *n* and returns the *n*th Fibonacci number as
a double word, following the [calling convention](../docs/ARCHITECTURE.md#calling-convention).
To run it in the emulator:

    ./acr200 examples/fib.ini

which computes fib(24) = 46368 (`B520`).

## The procedure

On entry FP points at the activation record, *n* is at FP+3 and the
caller's reserved result slot is at FP+4. The procedure keeps *a* and *b*
on the stack, top first [*b*, *a*], and uses its argument *n* as the loop
counter: SOBGTR decrements it in place and loops while it is still above
0. The update (*a*, *b*) = (*b*, *a* + *b*) is four instructions: CPYP
copies the pair, ADD forms *a* + *b*, SWP brings *b* back on top, and ST
writes *b* over the old *a*, which is always at FP-2. The procedure does not clean
up the stack: RETDL resets SP to FP first.

```
offset  bytes            instruction                  stack (top first)
   0    D1               LDZL             ; a = 0     [a]
   1    D1               LDZL                         [0, a]
   2    82               INC              ; b = 1     [b, a]
   3    20 03            LDW   FP+3       ; n
   5    86               TST
   6    56 08            BLEQ  done       ; +8: return 0 if n <= 0
loop:
   8    87               CPYP                         [b, a, b, a]
   9    8A               ADD                          [a+b, b, a]
  10    89               SWP                          [b, a+b, a]
  11    04 7E            ST    FP-2       ; b over a  [a+b, b]
  13    5E 03 78         SOBGTR FP+3, loop ; n = n - 1; loop (-8) while n > 0
done:                                                 [b, a]
  16    81               DLT                          [a]
  17    04 04            ST    FP+4       ; result slot: FP + 3 + 1 argument word
  19    41 00            RETDL 0          ; return, removing the 1 argument word
```

The procedure is 21 bytes, with an 8-byte loop. LDZL followed by INC makes
the constant 1 in 2 bytes, where LDCL 1 takes 5. SOBGTR needs the counter
to be a word or a double word on the stack; *n* is pushed with LDCW, so it
is tagged as a word.

## Code density

The same procedure (an iterative Fibonacci of a 16-bit *n*, returning 32
bits) compiled or written for x86, compared in bytes:

| Version | Procedure | Loop |
|---|---|---|
| ACR 200 (this example) | 21 | 8 |
| x86-64, gcc 16 `-Os` | 24 | |
| x86-32, gcc 16 `-Os` | 32 | 15 |
| x86-32, written by hand (`xchg`/`add`/`dec`/`jnz`) | 21 | 6 |

x86 keeps the counter and both values in registers; ACR 200 keeps them on
the stack and in the frame, but SOBGTR makes the loop control a single
3-byte instruction.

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
