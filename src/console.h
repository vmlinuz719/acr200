/*
 * console.h - The command interpreter (simh style) and terminal handling.
 *
 * Commands come from configuration files ("do <file>", or a file named on
 * the command line) and from the interactive prompt. Each command can be
 * abbreviated to any prefix; where a prefix matches several commands, the
 * one listed first in the command table wins (so "s" is "step", as in simh).
 */
#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdbool.h>

void console_initialize(void);

/* True if stdin is a terminal. */
bool console_is_interactive(void);

/* Switch the terminal to raw input while the machine runs, and back. */
void console_enter_run_mode(void);
void console_leave_run_mode(void);

/* Execute one command line. Returns false if the command failed. */
bool console_execute_line(const char *line);

/* Execute every line of a file. Returns false if the file could not be read. */
bool console_execute_file(const char *file_name);

/* Read and execute commands from stdin until "exit" or end of file. */
void console_command_loop(void);

bool console_exit_requested(void);

#endif /* CONSOLE_H */
