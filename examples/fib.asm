; Fibonacci example: computes fib(24) = 46368 (B520 hex).
; This is the source of the program in fib.ini; fib.md explains it.

#include "../asm/acr200.asm"

#addr at(0x100)
start:
    LDZL                    ; reserve the double word result
    LDCW 24                 ; n
    LDCW &fib
    CALLS
    HLT

#addr at(0x300)
fib:                        ;                  stack (top first)
    LDZL                    ; a = 0            [a]
    LDZL
    INC                     ; b = 1            [b, a]
    LDW FP+3                ; n
    TST
    BLEQ .done              ; return 0 if n <= 0
.loop:
    CPYP                    ;                  [b, a, b, a]
    ADD                     ;                  [a+b, b, a]
    SWP                     ;                  [b, a+b, a]
    ST FP-2                 ; b over a         [a+b, b]
    SOBGTR FP+3, .loop      ; n = n - 1; loop while n > 0
.done:                      ;                  [b, a]
    DLT                     ;                  [a]
    ST FP+4                 ; the result slot
    RETDL 0                 ; return, removing the 1 argument word
