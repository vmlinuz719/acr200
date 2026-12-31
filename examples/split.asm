; Split a string into words with SCAN and SEEK, and print each on its own line
;
;     customasm examples/split.asm -f binary -o split.bin
;     ./acr200
;     loadb split.bin
;     run 0x100

#include "../asm/acr200.asm"

CONSOLE             = 0xFF000       ; console MMIO address
TX_STATUS           = 2             ; console TX status register, bit 0 is RDY
TX_DATA             = 3             ; write here to print character if RDY

SEPARATORS          = " ,.!"        ; exactly 4; to have fewer, repeat one

            #addr   at(0x100)

;           The locals, below FP (which is 0 after a reset):
;           rest: STRING @ FP-3..-1, what has not been split yet
;           word: STRING @ FP-6..-4

start:      LDCS    [text_slice]    ; rest = text

.next:      LDCL    SEPARATORS
            SEEK                    ; skip separators; rest starts at a word
            BEQL    .done           ; or there is nothing else left

            CPY                     ; find the separator after the word
            LDCL    SEPARATORS
            SCAN                    ; it does not matter if there is none:
            SWP                     ; rest is then empty, at the end

            LDW     FP-4            ; word still runs to the end of the text:
            LDW     FP-1            ; cut it to where rest starts, at
            SUB                     ; length of word - length of rest
            TAKE

            LDCL    CONSOLE         ; print(word, CONSOLE)
            LDCW    &print          ; near procedure call
            CALLS

            LDCS    [newline_slice] ; print(newline_slice, CONSOLE)
            LDCL    CONSOLE
            LDCW    &print
            CALLS
            BR      .next

.done:      DLT                     ; delete rest
            HLT

            #align  16

TEXT                = "  The quick, brown fox... jumps!"
text_slice: DCSL    &text, $strlen(TEXT)
text:       DCS     TEXT

NEWLINE             = "\n"
newline_slice: DCSL &newline, $strlen(NEWLINE)
newline:    DCS     NEWLINE

            #align  16

;           void print(STRING message, void FAR *console)
;           message: STRING @ FP+5..7
;           console: void FAR * @ FP+3..4

print:      LDW     FP+7            ; get length of slice
            TST
            BEQL    .done           ; exit immediately if length zero

            PSHXL                   ; save index register + segment
            LDL     FP+3            ; reload it with the console address
            POPX

            LDCS    FP+5            ; get message slice pointer

.wait:      LDW     IX+TX_STATUS
            TST
            BGEQ    .wait           ; status will be negative if not RDY

            GETC                    ; get character and set Z on the last one
            ST      IX+TX_DATA      ; send it
            BNEQ    .wait           ; if any characters left, keep going

            DLT                     ; delete exhausted slice pointer
            POPX                    ; restore old index register + segment

.done:      RETDL   4               ; return and delete arguments off stack
