; Hello world using interrupts: the terminal interrupts whenever it is ready
; for a character, and the handler gives it the next one. The program is free
; to do something else meanwhile. hello.asm does the same by waiting for READY.
;
;     customasm examples/hello_irq.asm -f binary -o hello_irq.bin
;     ./acr200
;     loadb hello_irq.bin
;     run 0x100

#include "../asm/acr200.asm"

CONSOLE = 0xFF000           ; the console terminal's registers
TRANSMIT_STATUS = 2         ; offsets
TRANSMIT_DATA = 3
INTERRUPT_ENABLE = 0x4000   ; in the status register: bit 1

VECTOR = 0x40               ; the terminal's interrupt vector
FIRST_HANDLER_GATE = 2048   ; the gate of vector 0
GATE_TABLE = 0x1000         ; word address; must start a page (256 words)
GATE_PRESENT = 0x0200       ; in the second word of a gate, with CSEL (here 0)

PSW_EIE = 0x0040            ; external interrupt enable

TEXT = "Hello, world!\n"

; After a reset the CPU is in supervisor mode, at priority 0, and already on
; the interrupt stack (PSW.IST), so interrupts use the stack we are on.
#addr at(0x100)
start:
    LDCW GATE_TABLE / 256
    POPCGT
    LDCW PSW_EIE
    ORSW                    ; from here on the terminal can interrupt

    LDCS [message]
    LDCL CONSOLE
    LDCW &print
    CALLS                   ; returns at once

.wait:                      ; the program could do something else here
    LDW [rest+4]            ; the length of what is left to print
    TST
    BNEQ .wait
    HLT                     ; the last character is still sent

#align 16
message: DCSL &text, $strlen(TEXT)
text:    DCS TEXT

; What the handler works on.
rest:     DCSL &0, 0        ; the characters not sent yet
terminal: DL 0              ; the address of the terminal's registers

; print(string, console): start printing a string, which may be empty, and
; return. If another one is still being printed, wait for that first.
; Interrupts must be enabled.
;   FP+5  string: a character slice (pushed first)
;   FP+3  console: the address of the terminal's registers, a double word
; No result. Removes its arguments. Changes the flags.
#align 16
print:
    LDW [rest+4]
    TST
    BNEQ print
    LDW FP+7                ; the string's length, the last word of its slice
    TST
    BEQL .done
    LDCS FP+5
    ST [rest]
    LDL FP+3
    ST [terminal]
    PSHXL                   ; save ISEL:IX
    LDL FP+3
    POPX                    ; IX points to the terminal's registers
    LDCW INTERRUPT_ENABLE
    ST IX+TRANSMIT_STATUS   ; it is ready, so it interrupts right away
    POPX
.done:
    RETDL 4                 ; return, removing the 5 argument words

; The terminal is ready for a character. Input interrupts have the same vector,
; but this program does not enable them.
#align 16
terminal_interrupt:
    PSHXL                   ; save ISEL:IX                 [saved IX]
    LDL [terminal]
    POPX
    LDCS [rest]             ;                              [rest, saved IX]
    GETC                    ; Z if this is the last one    [character, rest, saved IX]
    ST IX+TRANSMIT_DATA     ; it interrupts again once this is sent
    ST [rest]               ; Z is kept                    [saved IX]
    BNEQ .done
    LDCW 0
    ST IX+TRANSMIT_STATUS   ; nothing left: no more interrupts
.done:
    POPX
    RET                     ; also restores the flags and the priority

; The only gate the program needs.
#addr at(GATE_TABLE + 2 * (FIRST_HANDLER_GATE + VECTOR))
    DW &terminal_interrupt
    DW GATE_PRESENT
