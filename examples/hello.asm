; Hello World
;
;     customasm examples/hello.asm -f binary -o hello.bin
;     ./acr200
;     loadb hello.bin
;     run 0x100

#include "../asm/acr200.asm"

CONSOLE             = 0xFF000       ; console MMIO address
TX_STATUS           = 2             ; console TX status register, bit 0 is RDY
TX_DATA             = 3             ; write here to print character if RDY

            #addr   at(0x100)

start:      LDCS    [msg_slice]     ; print(msg_slice, CONSOLE)
            LDCL    CONSOLE
            LDCW    &print          ; near procedure call
            CALLS

            HLT

            #align  16

MESSAGE             = "Hello World\n"
msg_slice:  DCSL    &msg_text, $strlen(MESSAGE)
msg_text:   DCS     MESSAGE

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
