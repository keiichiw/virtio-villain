/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_ACPIDBG_H
#define MACHINE_ACPIDBG_H

#include <stddef.h>
#include <stdint.h>

/* The ACPICA debugger behind /sys/kernel/debug/acpi/acpidbg. */
struct machine_acpidbg {
    int fd;
    long layer;
};

/* Mount debugfs when needed, open the debugger and wait for its prompt. */
int machine_acpidbg_open(struct machine_acpidbg *debugger, char *error, size_t error_size);
void machine_acpidbg_close(struct machine_acpidbg *debugger);
/* Run one command and return its output without the prompt. The caller frees it. */
char *machine_acpidbg_run(struct machine_acpidbg *debugger, const char *command, char *error,
                          size_t error_size);

#define MACHINE_ACPI_INTEGERS 256

/* The result of an Evaluate command as the debugger printed it. */
struct machine_acpi_value {
    /* 1 when an object was returned, else status holds the ACPICA exception */
    int returned;
    char status[48];
    /* Type of the returned object, such as Integer, Buffer, String or Package */
    char type[16];
    /* Every Integer of the result in order, including Package elements */
    uint64_t integers[MACHINE_ACPI_INTEGERS];
    size_t integer_count;
    /* Bytes of the first Buffer of the result */
    uint8_t *buffer;
    size_t length;
    /* Text of the first String of the result */
    char string[64];
};

/* Evaluate path with arguments in debugger syntax, which may be NULL. */
int machine_acpidbg_evaluate(struct machine_acpidbg *debugger, const char *path,
                             const char *arguments, struct machine_acpi_value *value,
                             char *error, size_t error_size);
void machine_acpi_value_release(struct machine_acpi_value *value);
/* Paths of every namespace object called name. The caller releases them. */
int machine_acpidbg_find(struct machine_acpidbg *debugger, const char *name, char ***paths,
                         size_t *count, char *error, size_t error_size);
void machine_acpidbg_paths_release(char **paths, size_t count);
/* Format bytes as a debugger buffer argument "(01 02 ...)" into text. */
void machine_acpidbg_buffer(const uint8_t *bytes, size_t length, char *text, size_t size);
/* Encode a UUID string as the 16 bytes that the ASL ToUUID macro produces. */
int machine_acpi_uuid(const char *text, uint8_t bytes[16]);

#endif
