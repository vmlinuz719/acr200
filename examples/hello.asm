; Hello world: prints a string on the console terminal, one character at a time.
;
;     customasm examples/hello.asm -f binary -o hello.bin
;     ./acr200
;     loadb hello.bin
;     run 0x100

#include "../asm/acr200.asm"

CONSOLE = 0xFF000           ; the console terminal's registers
TRANSMIT_DATA = 3           ; offset of the one that prints what is written to it

TEXT = "Hello, world!\n"

#addr at(0x100)
start:
    LDCS [slice]
    LDCL CONSOLE
    LDCW &print
    CALLS
    HLT

#align 16
slice: DCSL &text, $strlen(TEXT)
text:  DCS TEXT

; print(string, console): print a string, which may be empty.
;   FP+5  string: a character slice (pushed first)
;   FP+3  console: the address of the terminal's registers, a double word
; No result. Removes its arguments. Changes the flags.
#align 16
print:
    LDW FP+7                ; the string's length, the last word of its slice
    TST
    BEQL .done              ; GETC would trap
    LDL FP+3
    LDCW TRANSMIT_DATA
    ADD
    ST FP+3                 ; console = address of the output register
    LDCS FP+5               ;                       stack: [rest of string]
.loop:
    GETC                    ; Z if this is the last one    [character, rest]
    LDL FP+3
    ST (TOS)                ; print it; Z is kept          [rest]
    BNEQ .loop
.done:
    RETDL 4                 ; return, removing the 5 argument words
