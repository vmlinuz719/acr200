; Hello world: prints a string on the console terminal, one character at a time.
;
;     customasm examples/hello.asm -f binary -o hello.bin
;     ./acr200
;     loadb hello.bin
;     run 0x100

#include "../asm/acr200.asm"

TTY_OUT = 0xFF003           ; writing here prints a character
TEXT = "Hello, world!\n"

#addr at(0x100)
    LDCS [slice]
loop:
    GETC                    ; Z if this is the last character
    LDCL TTY_OUT
    ST (TOS)
    BNEQ loop
    HLT

#align 16
slice: DCSL &text, $strlen(TEXT)
text:  DCS TEXT
