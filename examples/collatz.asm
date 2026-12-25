; Collatz example: counts the steps from 27 to 1, which takes 111 (6F hex).
; This is the source of the program in collatz.ini; collatz.md explains it.

#include "../asm/acr200.asm"

#addr at(0x100)
start:
    LDZW                    ; reserve the word result
    LDCW 27                 ; n
    LDCW &collatz
    CALLS
    HLT

#addr at(0x300)
collatz:                    ;                             stack (top first)
    LDW FP+3                ; n                           [n]
    CVTLU                   ; unsigned double word
    LDZW
    ST FP+4                 ; count = 0, in the result slot
.loop:                      ;                             [n]
    LDZW
    DEC                     ; -1                          [-1, n]
    LSHL                    ; h = n / 2, C = n & 1, Z if h = 0
    BEQL .done              ; n was 1
    BLSSU .even             ; C clear: n was even
    CPY                     ; n odd: (3n + 1) / 2 = 3h + 2
    CPY                     ;                             [h, h, h]
    ADD
    ADD                     ;                             [3h]
    INC
    INC                     ;                             [3h + 2]
    AOBLEQ FP+4, .even      ; count + 1 for the 3n + 1 step (branch distance 0)
.even:
    AOBLEQ FP+4, .next      ; count + 1 for the halving (branch distance 0)
.next:
    BR .loop
.done:
    RETDL 0                 ; return, removing the 1 argument word
