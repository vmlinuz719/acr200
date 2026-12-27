/*
 * console.c - The command interpreter (simh style) and terminal handling.
 */
#include "console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <termios.h>
#include <unistd.h>

#include "device.h"
#include "loader.h"
#include "machine.h"
#include "memory.h"
#include "mmu.h"
#include "util.h"

#define MAXIMUM_LINE_LENGTH    1024
#define MAXIMUM_ARGUMENTS      32
#define MAXIMUM_DO_FILE_DEPTH  10
#define PROMPT                 "acr200> "

/* ---- Terminal handling ------------------------------------------------------ */

static bool stdin_is_terminal = false;
static bool terminal_in_run_mode = false;
static struct termios saved_terminal_settings;
static bool exit_requested = false;
static int do_file_depth = 0;

static void restore_terminal(void)
{
    if (stdin_is_terminal && terminal_in_run_mode) {
        tcsetattr(STDIN_FILENO, TCSANOW, &saved_terminal_settings);
        terminal_in_run_mode = false;
    }
}

void console_initialize(void)
{
    stdin_is_terminal = isatty(STDIN_FILENO);
    if (stdin_is_terminal) {
        tcgetattr(STDIN_FILENO, &saved_terminal_settings);
        atexit(restore_terminal);
    }
}

bool console_is_interactive(void)
{
    return stdin_is_terminal;
}

/*
 * While the machine runs, every keystroke goes straight to the console TTY:
 * no line editing, no echo, no signals from Ctrl-C, and CR is not turned
 * into LF. Ctrl-E (handled by the TTY) returns to the prompt.
 */
void console_enter_run_mode(void)
{
    if (!stdin_is_terminal) {
        return;
    }

    struct termios raw_settings = saved_terminal_settings;
    raw_settings.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
    raw_settings.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
    raw_settings.c_cc[VMIN] = 1;
    raw_settings.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw_settings);
    terminal_in_run_mode = true;
}

void console_leave_run_mode(void)
{
    restore_terminal();
}

bool console_exit_requested(void)
{
    return exit_requested;
}

/* ---- Argument helpers ----------------------------------------------------------- */

/* Split "name=value" in place. *value is NULL if there is no '='. */
static void split_option(char *option, char **name, char **value)
{
    *name = option;
    char *equals_sign = strchr(option, '=');
    if (equals_sign == NULL) {
        *value = NULL;
    } else {
        *equals_sign = '\0';
        *value = equals_sign + 1;
    }
}

/* Parse "cpuN" naming an existing CPU. */
static bool parse_cpu_name(const char *text, cpu_t **cpu)
{
    if (strncasecmp(text, "cpu", 3) != 0 || text[3] == '\0') {
        return false;
    }
    uint32_t cpu_id;
    if (!parse_number(text + 3, &cpu_id) || cpu_id >= (uint32_t)machine.cpu_count) {
        return false;
    }
    *cpu = &machine.cpus[cpu_id];
    return true;
}

static bool parse_physical_address(const char *text, physical_address_t *address)
{
    uint32_t number;
    if (!parse_number(text, &number) || number >= PHYSICAL_ADDRESS_SPACE_WORDS) {
        fprintf(stderr, "Invalid physical address: %s\n", text);
        return false;
    }
    *address = number;
    return true;
}

/*
 * Parse a code address: [selector:]offset[.byte], e.g. "0x1234", "2:0x100"
 * or "0x12:0x3456.1". The selector defaults to 0 and the byte to 0.
 */
static bool parse_code_address(const char *text, code_address_t *address)
{
    char buffer[64];
    snprintf(buffer, sizeof buffer, "%s", text);

    char *offset_text = buffer;
    char *selector_text = NULL;
    char *colon = strchr(buffer, ':');
    if (colon != NULL) {
        *colon = '\0';
        selector_text = buffer;
        offset_text = colon + 1;
    }

    char *byte_text = NULL;
    char *dot = strchr(offset_text, '.');
    if (dot != NULL) {
        *dot = '\0';
        byte_text = dot + 1;
    }

    uint32_t selector = 0;
    uint32_t offset = 0;
    uint32_t code_byte = 0;
    bool valid = parse_number(offset_text, &offset) && offset <= 0xFFFF;
    if (valid && selector_text != NULL) {
        valid = parse_number(selector_text, &selector) && selector <= 0xFF;
    }
    if (valid && byte_text != NULL) {
        valid = parse_number(byte_text, &code_byte) && code_byte <= 1;
    }
    if (!valid) {
        fprintf(stderr, "Invalid code address: %s (expected [selector:]offset[.byte])\n", text);
        return false;
    }

    *address = make_code_address((uint8_t)selector, (word_t)offset, code_byte);
    return true;
}

static device_t *find_device_or_complain(const char *name)
{
    device_t *device = device_find(name);
    if (device == NULL) {
        fprintf(stderr, "No device named %s\n", name);
    }
    return device;
}

/* ---- CPU registers for examine and deposit ------------------------------------- */

typedef enum {
    REGISTER_PC,
    REGISTER_CB,
    REGISTER_CSEL,
    REGISTER_SP,
    REGISTER_FP,
    REGISTER_SSEL,
    REGISTER_IX,
    REGISTER_ISEL,
    REGISTER_PSW,
    REGISTER_PDR,
    REGISTER_MCR,
    REGISTER_CGTR,
    REGISTER_ISP,
    REGISTER_ISSEL,
    REGISTER_COUNT,
} register_id_t;

typedef struct {
    const char *name;
    uint32_t maximum_value;
} register_description_t;

static const register_description_t registers[REGISTER_COUNT] = {
    [REGISTER_PC]   = { "pc",   0xFFFF },
    [REGISTER_CB]   = { "cb",   1 },
    [REGISTER_CSEL] = { "csel", 0xFF },
    [REGISTER_SP]   = { "sp",   0xFFFF },
    [REGISTER_FP]   = { "fp",   0xFFFF },
    [REGISTER_SSEL] = { "ssel", 0xFF },
    [REGISTER_IX]   = { "ix",   0xFFFF },
    [REGISTER_ISEL] = { "isel", 0xFF },
    [REGISTER_PSW]  = { "psw",  0xFFFF },
    [REGISTER_PDR]  = { "pdr",  PDR_PHYSICAL_PAGE_MASK },
    [REGISTER_MCR]  = { "mcr",  0xFFFF },
    [REGISTER_CGTR] = { "cgtr", 0xFFFF },
    [REGISTER_ISP]  = { "isp",  0xFFFF },
    [REGISTER_ISSEL] = { "issel", 0xFF },
};

/* Returns REGISTER_COUNT if `text` is not a register name. */
static register_id_t find_register(const char *text)
{
    for (int index = 0; index < REGISTER_COUNT; index++) {
        if (names_equal(text, registers[index].name)) {
            return (register_id_t)index;
        }
    }
    return REGISTER_COUNT;
}

static uint32_t get_register(cpu_t *cpu, register_id_t register_id)
{
    switch (register_id) {
    case REGISTER_PC:   return cpu->program_counter;
    case REGISTER_CB:   return cpu_psw_flag(cpu, PSW_CODE_BYTE) ? 1 : 0;
    case REGISTER_CSEL: return cpu->code_selector;
    case REGISTER_SP:   return cpu->stack_pointer;
    case REGISTER_FP:   return cpu->frame_pointer;
    case REGISTER_SSEL: return cpu->stack_selector;
    case REGISTER_IX:   return cpu->index;
    case REGISTER_ISEL: return cpu->index_selector;
    case REGISTER_PSW:  return cpu_get_psw(cpu);
    case REGISTER_PDR:  return cpu->page_directory_register;
    case REGISTER_MCR:  return cpu->math_control;
    case REGISTER_CGTR: return cpu->call_gate_table_page;
    case REGISTER_ISP:  return cpu->interrupt_stack_pointer;
    case REGISTER_ISSEL: return cpu->interrupt_stack_selector;
    case REGISTER_COUNT: break;
    }
    return 0;
}

static bool set_register(cpu_t *cpu, register_id_t register_id, uint32_t value)
{
    if (value > registers[register_id].maximum_value) {
        fprintf(stderr, "%s must be at most %X\n", registers[register_id].name, registers[register_id].maximum_value);
        return false;
    }

    switch (register_id) {
    case REGISTER_PC:   cpu->program_counter = (word_t)value; break;
    case REGISTER_CB:   cpu_set_psw_flag(cpu, PSW_CODE_BYTE, value != 0); break;
    case REGISTER_CSEL: cpu->code_selector = (uint8_t)value; break;
    case REGISTER_SP:   cpu->stack_pointer = (word_t)value; break;
    case REGISTER_FP:   cpu->frame_pointer = (word_t)value; break;
    case REGISTER_SSEL: cpu->stack_selector = (uint8_t)value; break;
    case REGISTER_IX:   cpu->index = (word_t)value; break;
    case REGISTER_ISEL: cpu->index_selector = (uint8_t)value; break;
    case REGISTER_PSW:  cpu_set_psw(cpu, (word_t)value); break;
    case REGISTER_PDR:  cpu->page_directory_register = (word_t)value; break;
    case REGISTER_MCR:  cpu->math_control = (word_t)value; break;
    case REGISTER_CGTR: cpu->call_gate_table_page = (word_t)value; break;
    case REGISTER_ISP:  cpu->interrupt_stack_pointer = (word_t)value; break;
    case REGISTER_ISSEL: cpu->interrupt_stack_selector = (uint8_t)value; break;
    case REGISTER_COUNT: return false;
    }

    /* As POPPD does: cached translations came from the old page directory. */
    if (register_id == REGISTER_PDR) {
        mmu_flush_tlb(cpu);
    }
    return true;
}

static void print_register(cpu_t *cpu, register_id_t register_id)
{
    printf("cpu%d %s: %04X\n", cpu->cpu_id, registers[register_id].name, get_register(cpu, register_id));
}

/* PSW flags: upper case when set, lower case when clear. */
static void format_psw_flags(cpu_t *cpu, char *buffer, size_t buffer_size)
{
    snprintf(buffer, buffer_size, "%s %s %s %s %s CB=%d %c%c%c%c",
             cpu_psw_flag(cpu, PSW_IN_PROGRESS) ? "IP" : "ip",
             cpu_psw_flag(cpu, PSW_INTERRUPT_STACK) ? "IST" : "ist",
             cpu_psw_flag(cpu, PSW_SUPERVISOR) ? "SVE" : "sve",
             cpu_psw_flag(cpu, PSW_INTERRUPT_ENABLE) ? "EIE" : "eie",
             cpu_psw_flag(cpu, PSW_VIRTUAL_MEMORY) ? "VME" : "vme",
             cpu_psw_flag(cpu, PSW_CODE_BYTE) ? 1 : 0,
             cpu_psw_flag(cpu, PSW_NEGATIVE) ? 'N' : 'n',
             cpu_psw_flag(cpu, PSW_ZERO) ? 'Z' : 'z',
             cpu_psw_flag(cpu, PSW_OVERFLOW) ? 'V' : 'v',
             cpu_psw_flag(cpu, PSW_CARRY) ? 'C' : 'c');
}

static void show_cpu(cpu_t *cpu)
{
    char address_text[16];
    char flags_text[48];
    format_code_address(cpu_get_code_address(cpu), address_text, sizeof address_text);
    format_psw_flags(cpu, flags_text, sizeof flags_text);

    printf("cpu%d: %s at %s, %llu instructions\n", cpu->cpu_id,
           cpu_run_state_name(cpu_get_run_state(cpu)), address_text,
           (unsigned long long)cpu->instruction_count);
    printf("  SSEL:SP=%02X:%04X FP=%04X  ISEL:IX=%02X:%04X  PDR=%03X\n",
           cpu->stack_selector, cpu->stack_pointer, cpu->frame_pointer,
           cpu->index_selector, cpu->index, cpu->page_directory_register);
    printf("  PSW=%04X priority=%d %s\n", cpu_get_psw(cpu), cpu_get_priority(cpu), flags_text);
    printf("  MCR=%04X CGTR=%04X ISSEL:ISP=%02X:%04X\n", cpu->math_control, cpu->call_gate_table_page,
           cpu->interrupt_stack_selector, cpu->interrupt_stack_pointer);
}

/* ---- Commands ------------------------------------------------------------------ */

typedef bool (*command_handler_t)(int argument_count, char **arguments);

typedef struct {
    const char *name;
    command_handler_t handler;
    const char *usage;
    const char *description;
} command_t;

static bool command_attach(int argument_count, char **arguments)
{
    if (argument_count != 3) {
        fprintf(stderr, "Usage: attach <device> <file>\n");
        return false;
    }
    device_t *device = find_device_or_complain(arguments[1]);
    if (device == NULL) {
        return false;
    }
    if (device->operations->attach == NULL) {
        fprintf(stderr, "%s cannot be attached to a file\n", device->name);
        return false;
    }
    return device->operations->attach(device, arguments[2]);
}

static bool command_detach(int argument_count, char **arguments)
{
    if (argument_count != 2) {
        fprintf(stderr, "Usage: detach <device>\n");
        return false;
    }
    device_t *device = find_device_or_complain(arguments[1]);
    if (device == NULL) {
        return false;
    }
    if (device->operations->detach == NULL) {
        fprintf(stderr, "%s cannot be attached to a file\n", device->name);
        return false;
    }
    device->operations->detach(device);
    return true;
}

static bool command_break(int argument_count, char **arguments)
{
    if (argument_count < 2) {
        fprintf(stderr, "Usage: break <address>...\n");
        return false;
    }
    for (int index = 1; index < argument_count; index++) {
        code_address_t address;
        if (!parse_code_address(arguments[index], &address)) {
            return false;
        }
        if (!machine_add_breakpoint(address)) {
            fprintf(stderr, "Too many breakpoints (at most %d)\n", MAXIMUM_BREAKPOINTS);
            return false;
        }
    }
    return true;
}

static bool command_nobreak(int argument_count, char **arguments)
{
    if (argument_count < 2) {
        fprintf(stderr, "Usage: nobreak <address>... | nobreak all\n");
        return false;
    }
    if (names_equal(arguments[1], "all")) {
        machine_remove_all_breakpoints();
        return true;
    }
    for (int index = 1; index < argument_count; index++) {
        code_address_t address;
        if (!parse_code_address(arguments[index], &address)) {
            return false;
        }
        if (!machine_remove_breakpoint(address)) {
            fprintf(stderr, "No breakpoint at %s\n", arguments[index]);
        }
    }
    return true;
}

static void examine_memory_range(physical_address_t first_address, physical_address_t last_address)
{
    for (physical_address_t address = first_address; address <= last_address; address++) {
        tagged_word_t word;
        memory_status_t status = physical_read(address, &word);
        if (status == MEMORY_OK) {
            printf("%05X: %04X  tag %X (%s)\n", address, word.value, word.tag, tag_name((word_tag_t)word.tag));
        } else {
            printf("%05X: %s\n", address, memory_status_name(status));
        }
    }
}

/* examine [cpuN] <register | address | first-last>... */
static bool command_examine(int argument_count, char **arguments)
{
    cpu_t *cpu = &machine.cpus[0];
    int first_item = 1;
    if (argument_count > 1 && parse_cpu_name(arguments[1], &cpu)) {
        first_item = 2;
    }
    if (first_item >= argument_count) {
        fprintf(stderr, "Usage: examine [cpuN] <register | address | first-last>...\n");
        return false;
    }

    for (int index = first_item; index < argument_count; index++) {
        char *item = arguments[index];
        register_id_t register_id = find_register(item);
        if (register_id != REGISTER_COUNT) {
            print_register(cpu, register_id);
            continue;
        }

        char *range_separator = strchr(item, '-');
        physical_address_t first_address;
        physical_address_t last_address;
        if (range_separator != NULL) {
            *range_separator = '\0';
            if (!parse_physical_address(item, &first_address) ||
                !parse_physical_address(range_separator + 1, &last_address)) {
                return false;
            }
        } else {
            if (!parse_physical_address(item, &first_address)) {
                return false;
            }
            last_address = first_address;
        }

        if (last_address < first_address) {
            fprintf(stderr, "Range end is before range start\n");
            return false;
        }
        examine_memory_range(first_address, last_address);
    }
    return true;
}

/* deposit [cpuN] <register | address> <value> [tag=N] */
static bool command_deposit(int argument_count, char **arguments)
{
    cpu_t *cpu = &machine.cpus[0];
    int position = 1;
    if (argument_count > 1 && parse_cpu_name(arguments[1], &cpu)) {
        position = 2;
    }
    if (argument_count - position < 2 || argument_count - position > 3) {
        fprintf(stderr, "Usage: deposit [cpuN] <register | address> <value> [tag=N]\n");
        return false;
    }

    const char *target = arguments[position];
    uint32_t value;
    if (!parse_number(arguments[position + 1], &value)) {
        fprintf(stderr, "Invalid value: %s\n", arguments[position + 1]);
        return false;
    }

    register_id_t register_id = find_register(target);
    if (register_id != REGISTER_COUNT) {
        return set_register(cpu, register_id, value);
    }

    if (value > 0xFFFF) {
        fprintf(stderr, "Value must fit in 16 bits\n");
        return false;
    }

    word_tag_t tag = TAG_WORD;
    if (argument_count - position == 3) {
        char *option_name;
        char *option_value;
        split_option(arguments[position + 2], &option_name, &option_value);
        uint32_t tag_number;
        if (!names_equal(option_name, "tag") || option_value == NULL ||
            !parse_number(option_value, &tag_number) || tag_number > TAG_MASK) {
            fprintf(stderr, "Expected tag=N with N from 0 to %X\n", TAG_MASK);
            return false;
        }
        tag = (word_tag_t)tag_number;
    }

    physical_address_t address;
    if (!parse_physical_address(target, &address)) {
        return false;
    }
    memory_status_t status = physical_write(address, make_tagged_word((word_t)value, tag));
    if (status != MEMORY_OK) {
        fprintf(stderr, "%05X: %s\n", address, memory_status_name(status));
        return false;
    }
    return true;
}

/* load <file> [address]: raw 16-bit little-endian words into physical memory. */
static bool command_load(int argument_count, char **arguments)
{
    if (argument_count < 2 || argument_count > 3) {
        fprintf(stderr, "Usage: load <file> [physical address]\n");
        return false;
    }

    physical_address_t address = 0;
    if (argument_count == 3 && !parse_physical_address(arguments[2], &address)) {
        return false;
    }

    FILE *file = fopen(arguments[1], "rb");
    if (file == NULL) {
        perror(arguments[1]);
        return false;
    }

    uint32_t words_loaded = 0;
    bool succeeded = true;
    int low_byte;
    while ((low_byte = fgetc(file)) != EOF) {
        int high_byte = fgetc(file);
        if (high_byte == EOF) {
            fprintf(stderr, "Warning: %s has an odd number of bytes; last byte ignored\n", arguments[1]);
            break;
        }

        word_t value = (word_t)(low_byte | (high_byte << 8));
        memory_status_t status = physical_write(address + words_loaded, make_tagged_word(value, TAG_WORD));
        if (status != MEMORY_OK) {
            fprintf(stderr, "%05X: %s\n", address + words_loaded, memory_status_name(status));
            succeeded = false;
            break;
        }
        words_loaded++;
    }
    fclose(file);

    printf("Loaded %u words at %05X\n", words_loaded, address);
    return succeeded;
}

/* loadb <file> [address]: raw bytes, high byte of each word first. */
static bool command_load_binary(int argument_count, char **arguments)
{
    if (argument_count < 2 || argument_count > 3) {
        fprintf(stderr, "Usage: loadb <file> [physical address]\n");
        return false;
    }
    physical_address_t address = 0;
    if (argument_count == 3 && !parse_physical_address(arguments[2], &address)) {
        return false;
    }
    return load_binary_file(arguments[1], address);
}

/* loads <file>: Motorola S-records, which carry their own (byte) addresses. */
static bool command_load_s_records(int argument_count, char **arguments)
{
    if (argument_count != 2) {
        fprintf(stderr, "Usage: loads <file>\n");
        return false;
    }
    return load_s_record_file(arguments[1]);
}

static bool set_cpu_options(int argument_count, char **arguments)
{
    for (int index = 2; index < argument_count; index++) {
        char *option_name;
        char *option_value;
        split_option(arguments[index], &option_name, &option_value);

        if (names_equal(option_name, "count")) {
            uint32_t cpu_count;
            if (option_value == NULL || !parse_number(option_value, &cpu_count) ||
                !machine_set_cpu_count((int)cpu_count)) {
                fprintf(stderr, "count must be 1 to %d\n", MAXIMUM_CPUS);
                return false;
            }
        } else {
            fprintf(stderr, "cpu has no option %s\n", option_name);
            return false;
        }
    }
    return true;
}

static bool set_memory_options(int argument_count, char **arguments)
{
    for (int index = 2; index < argument_count; index++) {
        char *option_name;
        char *option_value;
        split_option(arguments[index], &option_name, &option_value);

        if (names_equal(option_name, "size")) {
            uint32_t size_in_words;
            if (option_value == NULL || !parse_number(option_value, &size_in_words) ||
                !memory_set_size(size_in_words)) {
                fprintf(stderr, "size must be a multiple of %u words, at most %uK (%X)\n",
                        WORDS_PER_PAGE, MAXIMUM_MEMORY_WORDS / 1024, MAXIMUM_MEMORY_WORDS);
                return false;
            }
        } else {
            fprintf(stderr, "memory has no option %s\n", option_name);
            return false;
        }
    }
    return true;
}

static bool command_set(int argument_count, char **arguments)
{
    if (argument_count < 3) {
        fprintf(stderr, "Usage: set cpu count=N | set memory size=N | set <device> <option>[=value]...\n");
        return false;
    }

    if (names_equal(arguments[1], "cpu")) {
        return set_cpu_options(argument_count, arguments);
    }
    if (names_equal(arguments[1], "memory")) {
        return set_memory_options(argument_count, arguments);
    }

    device_t *device = find_device_or_complain(arguments[1]);
    if (device == NULL) {
        return false;
    }
    for (int index = 2; index < argument_count; index++) {
        char *option_name;
        char *option_value;
        split_option(arguments[index], &option_name, &option_value);
        if (!device_set_option(device, option_name, option_value)) {
            return false;
        }
    }
    return true;
}

static void show_memory(void)
{
    uint32_t size_in_words = memory_get_size();
    printf("memory: %uK words (%05X), I/O page %05X-%05X\n",
           size_in_words / 1024, size_in_words, IO_PAGE_BASE,
           IO_PAGE_BASE + IO_PAGE_SIZE_WORDS - 1);
}

static void show_device_table(void)
{
    printf("%-8s %-9s %-11s %-5s %-6s %s\n", "device", "state", "registers", "level", "vector", "description");
    for (int index = 0; index < device_count(); index++) {
        device_t *device = device_get(index);
        printf("%-8s %-9s %05X-%05X %-5d %04X   %s\n", device->name,
               device->enabled ? "enabled" : "disabled",
               device->register_base, device->register_base + device->register_count - 1,
               device->interrupt_level, device->interrupt_vector, device->description);
    }
}

static void show_breakpoints(void)
{
    if (machine.breakpoint_count == 0) {
        printf("No breakpoints\n");
        return;
    }
    for (int index = 0; index < machine.breakpoint_count; index++) {
        char address_text[16];
        format_code_address(machine.breakpoints[index], address_text, sizeof address_text);
        printf("breakpoint at %s\n", address_text);
    }
}

static void show_all_cpus(void)
{
    for (int index = 0; index < machine.cpu_count; index++) {
        show_cpu(&machine.cpus[index]);
    }
}

static void show_configuration(void)
{
    printf("%d CPU%s\n", machine.cpu_count, machine.cpu_count == 1 ? "" : "s");
    show_all_cpus();
    show_memory();
    for (int index = 0; index < device_count(); index++) {
        device_show(device_get(index), stdout);
    }
}

static bool command_show(int argument_count, char **arguments)
{
    if (argument_count == 1 || names_equal(arguments[1], "configuration")) {
        show_configuration();
        return true;
    }

    const char *subject = arguments[1];
    cpu_t *cpu;
    if (names_equal(subject, "cpu") || names_equal(subject, "cpus")) {
        show_all_cpus();
    } else if (parse_cpu_name(subject, &cpu)) {
        show_cpu(cpu);
    } else if (names_equal(subject, "memory")) {
        show_memory();
    } else if (names_equal(subject, "devices")) {
        show_device_table();
    } else if (names_equal(subject, "breakpoints")) {
        show_breakpoints();
    } else {
        device_t *device = find_device_or_complain(subject);
        if (device == NULL) {
            return false;
        }
        device_show(device, stdout);
    }
    return true;
}

/* go [address]: continue (or start CPU 0 at a code address). */
static bool command_go(int argument_count, char **arguments)
{
    if (argument_count > 2) {
        fprintf(stderr, "Usage: go [[selector:]offset[.byte]]\n");
        return false;
    }
    if (argument_count == 2) {
        code_address_t address;
        if (!parse_code_address(arguments[1], &address)) {
            return false;
        }
        cpu_set_code_address(&machine.cpus[0], address);
    }
    machine_go();
    return true;
}

/* run [address]: reset the machine, then go. */
static bool command_run(int argument_count, char **arguments)
{
    if (argument_count > 2) {
        fprintf(stderr, "Usage: run [[selector:]offset[.byte]]\n");
        return false;
    }
    code_address_t address = 0;
    if (argument_count == 2 && !parse_code_address(arguments[1], &address)) {
        return false;
    }
    machine_reset();
    cpu_set_code_address(&machine.cpus[0], address);
    machine_go();
    return true;
}

/* step [cpuN] [count] */
static bool command_step(int argument_count, char **arguments)
{
    cpu_t *cpu = &machine.cpus[0];
    int position = 1;
    if (argument_count > position && parse_cpu_name(arguments[position], &cpu)) {
        position++;
    }

    uint32_t count = 1;
    if (argument_count > position) {
        if (!parse_number(arguments[position], &count) || count == 0) {
            fprintf(stderr, "Invalid step count: %s\n", arguments[position]);
            return false;
        }
        position++;
    }
    if (argument_count > position) {
        fprintf(stderr, "Usage: step [cpuN] [count]\n");
        return false;
    }

    machine_step(cpu, count);
    return true;
}

static bool command_reset(int argument_count, char **arguments)
{
    (void)arguments;
    if (argument_count != 1) {
        fprintf(stderr, "Usage: reset\n");
        return false;
    }
    machine_reset();
    return true;
}

static bool command_do(int argument_count, char **arguments)
{
    if (argument_count != 2) {
        fprintf(stderr, "Usage: do <file>\n");
        return false;
    }
    return console_execute_file(arguments[1]);
}

static bool command_exit(int argument_count, char **arguments)
{
    (void)argument_count;
    (void)arguments;
    exit_requested = true;
    return true;
}

static bool command_help(int argument_count, char **arguments);

/* Order matters: an abbreviation matches the first command it is a prefix of. */
static const command_t commands[] = {
    { "attach",  command_attach,  "attach <device> <file>",                  "connect a file to a device" },
    { "break",   command_break,   "break <code address>...",                 "set breakpoints on instruction syllables" },
    { "deposit", command_deposit, "deposit [cpuN] <reg|address> <value> [tag=N]", "change a register or a word of physical memory" },
    { "detach",  command_detach,  "detach <device>",                         "disconnect a device's file" },
    { "do",      command_do,      "do <file>",                               "execute commands from a file" },
    { "examine", command_examine, "examine [cpuN] <reg|address|first-last>...", "show registers or physical memory" },
    { "exit",    command_exit,    "exit",                                    "leave the emulator" },
    { "go",      command_go,      "go [code address]",                       "continue running (CPU 0 at the address if given)" },
    { "help",    command_help,    "help",                                    "list commands" },
    { "load",    command_load,    "load <file> [address]",                   "load raw little-endian words into physical memory" },
    { "loadb",   command_load_binary, "loadb <file> [address]",              "load raw bytes, high byte of each word first" },
    { "loads",   command_load_s_records, "loads <file>",                     "load Motorola S-records (byte addresses)" },
    { "nobreak", command_nobreak, "nobreak <code address>... | nobreak all", "remove breakpoints" },
    { "quit",    command_exit,    "quit",                                    "leave the emulator" },
    { "run",     command_run,     "run [code address]",                      "reset, then run CPU 0 from the address (default 0)" },
    { "reset",   command_reset,   "reset",                                   "reset all CPUs and devices" },
    { "step",    command_step,    "step [cpuN] [count]",                     "execute instructions on one CPU" },
    { "set",     command_set,     "set cpu|memory|<device> <option>[=value]...", "change the configuration" },
    { "show",    command_show,    "show [cpu|cpuN|memory|devices|breakpoints|<device>]", "show the configuration" },
};
#define COMMAND_COUNT (sizeof commands / sizeof commands[0])

static bool command_help(int argument_count, char **arguments)
{
    (void)argument_count;
    (void)arguments;
    for (size_t index = 0; index < COMMAND_COUNT; index++) {
        printf("  %-50s %s\n", commands[index].usage, commands[index].description);
    }
    printf("\nNumbers are decimal unless written 0x.. (hex), 0o.. (octal) or 0b.. (binary);\n"
           "a K or M suffix multiplies by 1024 or 1048576.\n"
           "Code addresses are [selector:]offset[.byte], e.g. 0x12:0x3400.1.\n"
           "Registers: pc cb csel sp fp ssel ix isel psw pdr mcr cgtr isp issel.\n"
           "Press Ctrl-E to stop a running machine.\n");
    return true;
}

static const command_t *find_command(const char *name)
{
    for (size_t index = 0; index < COMMAND_COUNT; index++) {
        if (is_prefix_of(name, commands[index].name)) {
            return &commands[index];
        }
    }
    return NULL;
}

/* ---- Executing lines and files -------------------------------------------------- */

static bool is_comment_or_blank(const char *line)
{
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    return *line == '\0' || *line == '\n' || *line == '\r' || *line == '#' || *line == ';';
}

bool console_execute_line(const char *line)
{
    if (is_comment_or_blank(line)) {
        return true;
    }

    char buffer[MAXIMUM_LINE_LENGTH];
    snprintf(buffer, sizeof buffer, "%s", line);

    char *arguments[MAXIMUM_ARGUMENTS];
    int argument_count = 0;
    char *save_pointer = NULL;
    char *token = strtok_r(buffer, " \t\r\n", &save_pointer);
    while (token != NULL) {
        if (argument_count == MAXIMUM_ARGUMENTS) {
            fprintf(stderr, "Too many arguments\n");
            return false;
        }
        arguments[argument_count] = token;
        argument_count++;
        token = strtok_r(NULL, " \t\r\n", &save_pointer);
    }

    const command_t *command = find_command(arguments[0]);
    if (command == NULL) {
        fprintf(stderr, "Unknown command: %s (type help for a list)\n", arguments[0]);
        return false;
    }
    return command->handler(argument_count, arguments);
}

bool console_execute_file(const char *file_name)
{
    if (do_file_depth >= MAXIMUM_DO_FILE_DEPTH) {
        fprintf(stderr, "do files nested too deeply\n");
        return false;
    }

    FILE *file = fopen(file_name, "r");
    if (file == NULL) {
        perror(file_name);
        return false;
    }

    do_file_depth++;
    char line[MAXIMUM_LINE_LENGTH];
    int line_number = 0;
    while (!exit_requested && fgets(line, sizeof line, file) != NULL) {
        line_number++;
        if (!console_execute_line(line)) {
            fprintf(stderr, "  (at %s line %d)\n", file_name, line_number);
        }
    }
    do_file_depth--;

    fclose(file);
    return true;
}

void console_command_loop(void)
{
    char line[MAXIMUM_LINE_LENGTH];

    while (!exit_requested) {
        if (stdin_is_terminal) {
            printf(PROMPT);
            fflush(stdout);
        }
        if (fgets(line, sizeof line, stdin) == NULL) {
            if (stdin_is_terminal) {
                printf("\n");
            }
            break;
        }
        console_execute_line(line);
    }
}
