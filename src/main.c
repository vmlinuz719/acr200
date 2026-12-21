/*
 * main.c - Entry point of the ACR 200 emulator.
 *
 * Usage: acr200 [configuration-file]
 *
 * The configuration file, if given, is executed as with "do"; then commands
 * are read from stdin until "exit" or end of file.
 */
#include <stdio.h>

#include "console.h"
#include "machine.h"

int main(int argument_count, char **arguments)
{
    if (argument_count > 2) {
        fprintf(stderr, "Usage: %s [configuration-file]\n", arguments[0]);
        return 1;
    }

    /* Line-buffer stdout so messages interleave sensibly with stderr when piped. */
    setvbuf(stdout, NULL, _IOLBF, 0);

    console_initialize();
    if (!machine_initialize()) {
        return 1;
    }

    if (console_is_interactive()) {
        printf("ACR 200 emulator. Type help for commands; Ctrl-E stops a running machine.\n");
    }

    if (argument_count == 2) {
        console_execute_file(arguments[1]);
    }
    if (!console_exit_requested()) {
        console_command_loop();
    }

    machine_shutdown();
    return 0;
}
