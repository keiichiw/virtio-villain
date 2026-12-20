/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Client of the kernel ACPICA debugger. The debugger prints "\n- " when it
 * waits for a command and "\n% " when it waits during method execution, so
 * the output of a command ends at either prompt.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#include "machine/acpidbg.h"

#define DEBUGFS "/sys/kernel/debug"
#define ACPIDBG DEBUGFS "/acpi/acpidbg"
#define DEBUG_LAYER "/sys/module/acpi/parameters/debug_layer"
/* ACPI_CA_DEBUGGER, whose buffer dumps the debugger prints only when enabled */
#define DEBUGGER_LAYER 0x200L
#define TIMEOUT_MS 20000
#define OUTPUT_LIMIT (16u << 20)

static int prompted(const char *output, size_t length)
{
    if (length >= 2 && (output[length - 2] == '-' || output[length - 2] == '%') &&
        output[length - 1] == ' ')
        return length == 2 || output[length - 3] == '\n';
    return 0;
}

/* Read until the next prompt and return the output before it. */
static char *read_output(int fd, char *error, size_t error_size)
{
    size_t length = 0, capacity = 4096;
    char *output = malloc(capacity);
    if (!output) {
        snprintf(error, error_size, "cannot allocate debugger output");
        return NULL;
    }
    for (;;) {
        struct pollfd poller = {.fd = fd, .events = POLLIN};
        int ready = poll(&poller, 1, TIMEOUT_MS);
        if (ready <= 0) {
            snprintf(error, error_size, "the ACPI debugger %s",
                     ready ? strerror(errno) : "printed no prompt within 20 s");
            break;
        }
        if (length + 1 >= capacity) {
            char *grown = capacity < OUTPUT_LIMIT ? realloc(output, capacity * 2) : NULL;
            if (!grown) {
                snprintf(error, error_size, "debugger output exceeds %u bytes", OUTPUT_LIMIT);
                break;
            }
            output = grown;
            capacity *= 2;
        }
        ssize_t bytes = read(fd, output + length, capacity - length - 1);
        if (bytes < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (bytes <= 0) {
            snprintf(error, error_size, "cannot read the ACPI debugger: %s",
                     bytes ? strerror(errno) : "end of file");
            break;
        }
        length += (size_t)bytes;
        if (prompted(output, length)) {
            output[length - 2] = '\0';
            return output;
        }
    }
    free(output);
    return NULL;
}

/* Read the debug layer mask, whose sysfs text ends with "debug_layer = 0x...". */
static long read_layer(void)
{
    FILE *stream = fopen(DEBUG_LAYER, "re");
    char line[256];
    long layer = -1;
    while (stream && fgets(line, sizeof(line), stream)) {
        unsigned long value;
        if (sscanf(line, "debug_layer = 0x%lx", &value) == 1)
            layer = (long)value;
    }
    if (stream)
        fclose(stream);
    return layer;
}

static int write_layer(long layer)
{
    FILE *stream = fopen(DEBUG_LAYER, "we");
    if (!stream)
        return -1;
    int status = fprintf(stream, "0x%lx\n", layer) < 0 ? -1 : 0;
    return fclose(stream) || status ? -1 : 0;
}

int machine_acpidbg_open(struct machine_acpidbg *debugger, char *error, size_t error_size)
{
    debugger->layer = read_layer();
    if (debugger->layer < 0 || write_layer(debugger->layer | DEBUGGER_LAYER) < 0) {
        snprintf(error, error_size, "cannot enable the debugger layer in %s", DEBUG_LAYER);
        return -1;
    }
    if (access(ACPIDBG, F_OK) < 0 && mount("debugfs", DEBUGFS, "debugfs", 0, NULL) < 0 &&
        errno != EBUSY) {
        snprintf(error, error_size, "cannot mount debugfs: %s", strerror(errno));
        write_layer(debugger->layer);
        return -1;
    }
    debugger->fd = open(ACPIDBG, O_RDWR | O_CLOEXEC);
    if (debugger->fd < 0) {
        snprintf(error, error_size, "cannot open %s: %s", ACPIDBG, strerror(errno));
        write_layer(debugger->layer);
        return -1;
    }
    char *banner = read_output(debugger->fd, error, error_size);
    if (!banner) {
        machine_acpidbg_close(debugger);
        return -1;
    }
    free(banner);
    return 0;
}

/* Drop output until the debugger thread ended, which reads as end of file. */
static void drain(int fd)
{
    char buffer[256];
    for (;;) {
        struct pollfd poller = {.fd = fd, .events = POLLIN};
        if (poll(&poller, 1, TIMEOUT_MS) <= 0)
            return;
        ssize_t bytes = read(fd, buffer, sizeof(buffer));
        if (bytes < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (bytes <= 0)
            return;
    }
}

void machine_acpidbg_close(struct machine_acpidbg *debugger)
{
    /*
     * Closing the file while the debugger waits for a command fails that wait,
     * and the debugger then logs an exception on the console, where it can split
     * a line of the test protocol. Quit ends the command loop without an error.
     */
    static const char quit[] = "quit\n";
    if (debugger->fd >= 0) {
        if (write(debugger->fd, quit, sizeof(quit) - 1) == (ssize_t)sizeof(quit) - 1)
            drain(debugger->fd);
        close(debugger->fd);
    }
    debugger->fd = -1;
    if (debugger->layer >= 0)
        write_layer(debugger->layer);
}

char *machine_acpidbg_run(struct machine_acpidbg *debugger, const char *command, char *error,
                          size_t error_size)
{
    size_t length = strlen(command);
    char *line = malloc(length + 2);
    if (!line) {
        snprintf(error, error_size, "cannot allocate the debugger command");
        return NULL;
    }
    memcpy(line, command, length);
    line[length++] = '\n';
    for (size_t written = 0; written < length;) {
        ssize_t bytes = write(debugger->fd, line + written, length - written);
        if (bytes < 0 && errno == EINTR)
            continue;
        if (bytes <= 0) {
            snprintf(error, error_size, "cannot write to the ACPI debugger: %s",
                     bytes ? strerror(errno) : "no progress");
            free(line);
            return NULL;
        }
        written += (size_t)bytes;
    }
    free(line);
    return read_output(debugger->fd, error, error_size);
}

static int hex_digit(char c)
{
    return isdigit((unsigned char)c) ? c - '0' :
           c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Read the bytes of a buffer dump, whose lines hold "XXXX: " and hex pairs before "//". */
static size_t read_dump(const char *text, uint8_t *bytes, size_t length)
{
    size_t got = 0;
    const char *line = text;
    while (got < length && line && *line) {
        const char *offset = line;
        while (*offset == ' ')
            ++offset;
        const char *colon = strstr(offset, ": ");
        const char *end = strchr(line, '\n');
        if (colon && (!end || colon < end) && colon - offset == 4) {
            const char *at = colon + 2;
            while (got < length && hex_digit(at[0]) >= 0 && hex_digit(at[1]) >= 0 &&
                   at[2] == ' ') {
                bytes[got++] = (uint8_t)(hex_digit(at[0]) << 4 | hex_digit(at[1]));
                at += 3;
            }
        }
        line = end ? end + 1 : NULL;
    }
    return got;
}

static void parse_value(const char *output, struct machine_acpi_value *value)
{
    const char *failed = strstr(output, "failed with status ");
    if (failed) {
        sscanf(failed + strlen("failed with status "), "%47s", value->status);
        return;
    }
    const char *returned = strstr(output, "returned object");
    if (!returned)
        return;
    value->returned = 1;
    const char *type = strchr(returned, '[');
    if (type)
        sscanf(type + 1, "%15[^]]", value->type);
    for (const char *at = returned; (at = strstr(at, "[Integer] = "));) {
        at += strlen("[Integer] = ");
        if (value->integer_count < MACHINE_ACPI_INTEGERS)
            value->integers[value->integer_count++] = strtoull(at, NULL, 16);
    }
    const char *string = strstr(returned, "[String] Length ");
    const char *quote = string ? strchr(string, '"') : NULL;
    if (quote)
        sscanf(quote + 1, "%63[^\"]", value->string);
    const char *buffer = strstr(returned, "[Buffer] Length ");
    unsigned long length;
    if (!buffer || sscanf(buffer + strlen("[Buffer] Length "), "%lx", &length) != 1)
        return;
    value->buffer = calloc(length ? length : 1, 1);
    if (!value->buffer)
        return;
    const char *dump = strchr(buffer, '=');
    value->length = dump ? read_dump(dump + 1, value->buffer, length) : 0;
}

int machine_acpidbg_evaluate(struct machine_acpidbg *debugger, const char *path,
                             const char *arguments, struct machine_acpi_value *value,
                             char *error, size_t error_size)
{
    memset(value, 0, sizeof(*value));
    size_t size = strlen(path) + (arguments ? strlen(arguments) : 0) + 16;
    char *command = malloc(size);
    if (!command) {
        snprintf(error, error_size, "cannot allocate the debugger command");
        return -1;
    }
    snprintf(command, size, "Evaluate %s%s%s", path, arguments ? " " : "",
             arguments ? arguments : "");
    char *output = machine_acpidbg_run(debugger, command, error, error_size);
    free(command);
    if (!output)
        return -1;
    parse_value(output, value);
    free(output);
    if (!value->returned && !value->status[0]) {
        snprintf(error, error_size, "the debugger printed no result for %s", path);
        return -1;
    }
    return 0;
}

void machine_acpi_value_release(struct machine_acpi_value *value)
{
    free(value->buffer);
    value->buffer = NULL;
    value->length = 0;
}

int machine_acpidbg_find(struct machine_acpidbg *debugger, const char *name, char ***paths,
                         size_t *count, char *error, size_t error_size)
{
    char command[64];
    snprintf(command, sizeof(command), "Find %s", name);
    char *output = machine_acpidbg_run(debugger, command, error, error_size);
    if (!output)
        return -1;
    *paths = NULL;
    *count = 0;
    int status = 0;
    char *save = NULL;
    for (char *line = strtok_r(output, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char path[256];
        if (sscanf(line, " %255s", path) != 1 || path[0] != '\\')
            continue;
        char **grown = realloc(*paths, (*count + 1) * sizeof(**paths));
        char *copy = grown ? strdup(path) : NULL;
        if (grown)
            *paths = grown;
        if (!copy) {
            snprintf(error, error_size, "cannot allocate the path list");
            status = -1;
            break;
        }
        (*paths)[(*count)++] = copy;
    }
    free(output);
    if (status < 0)
        machine_acpidbg_paths_release(*paths, *count);
    return status;
}

void machine_acpidbg_paths_release(char **paths, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        free(paths[i]);
    free(paths);
}

void machine_acpidbg_buffer(const uint8_t *bytes, size_t length, char *text, size_t size)
{
    size_t used = (size_t)snprintf(text, size, "(");
    for (size_t i = 0; i < length && used < size; ++i)
        used += (size_t)snprintf(text + used, size - used, i ? " %02X" : "%02X", bytes[i]);
    if (used < size)
        snprintf(text + used, size - used, ")");
}

int machine_acpi_uuid(const char *text, uint8_t bytes[16])
{
    /* ToUUID stores the first three fields little endian and the rest in order. */
    static const unsigned order[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    uint8_t raw[16];
    unsigned count = 0;
    for (const char *at = text; *at && count < 16; ++at) {
        if (*at == '-')
            continue;
        int high = hex_digit(at[0]), low = high < 0 ? -1 : hex_digit(at[1]);
        if (low < 0)
            return -1;
        raw[count++] = (uint8_t)(high << 4 | low);
        ++at;
    }
    if (count != 16)
        return -1;
    for (unsigned i = 0; i < 16; ++i)
        bytes[i] = raw[order[i]];
    return 0;
}
