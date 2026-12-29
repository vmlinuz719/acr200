; Build a string from parts with ADD, then print it
;
;     customasm examples/append.asm -f binary -o append.bin
;     ./acr200
;     loadb append.bin
;     run 0x100

#include "../asm/acr200.asm"

CONSOLE             = 0xFF000       ; console MMIO address
TX_STATUS           = 2             ; console TX status register, bit 0 is RDY
TX_DATA             = 3             ; write here to print character if RDY

BUFFER_SIZE         = 40            ; in characters

            #addr   at(0x100)

;           The locals, below FP (which is 0 after a reset):
;           parts left: WORD @ FP-1
;           room:       STRING @ FP-4..-2, the part of the buffer still free

start:      LDCL    &parts          ; IX points to the slice of the next part
            POPX
            LDCW    PART_COUNT
            LDCS    [buffer_slice]  ; at first, all of the buffer is free

.next:      LDCS    (IX)+
            ADD                     ; append the part; room moves past it
            BVS     .built          ; it was cut off: the buffer is full
            SOBGTR  FP-1, .next

.built:     LDCL    &buffer         ; the string is what is not free:
            LDCW    BUFFER_SIZE
            LDW     FP-2            ; length of room
            SUB
            MKCS                    ; print(string, CONSOLE)
            LDCL    CONSOLE
            LDCW    &print          ; near procedure call
            CALLS

            DLTP                    ; delete the locals
            HLT

            #align  16

HELLO               = "Hello, "
NAME                = "ACR 200"
ENDING              = "!\n"
PART_COUNT          = 3

parts:      DCSL    &hello_text, $strlen(HELLO)
            DCSL    &name_text, $strlen(NAME)
            DCSL    &ending_text, $strlen(ENDING)

hello_text:  DCS    HELLO
name_text:   DCS    NAME
ending_text: DCS    ENDING

buffer_slice: DCSL  &buffer, BUFFER_SIZE
buffer:     #res    BUFFER_SIZE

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
