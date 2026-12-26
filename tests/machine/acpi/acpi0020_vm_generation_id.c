/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0020: The VM Generation ID is stable and changes with a restore.
 *
 * The Microsoft Virtual Machine Generation ID paper describes a device with
 * a _HID, a _CID and _DDN of "VM_Gen_Counter" and an ADDR object. ADDR
 * evaluates to a Package with the low and high 32 bits of the address of a
 * 16 byte ID. The ID is aligned to 8 bytes and lies outside the ranges that
 * the memory map reports as usable RAM or ACPI reclaimable memory. It keeps
 * its value while the VM runs. Every start from a snapshot changes it and
 * signals the device with notification 80h. Linux then reseeds its random
 * number generator, which the kernel log shows. A sidecar that sets the ID
 * passes it as machine.guid, and the ID must then match that value with
 * its first three fields in little endian order. Otherwise the sidecar
 * saves and restores the VM.
 */
#include <dirent.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/acpidbg.h"
#include "machine/guest.h"
#include "machine/host.h"

#define ID_SIZE 16
#define COUNTER "VM_Gen_Counter"
#define MAX_BUTTONS 8
#define RESTORE_TIMEOUT_MS 120000
#define NOTIFY_TIMEOUT_MS 5000
#define RESEEDED "crng reseeded due to virtual machine fork"

static int check_string(struct machine_acpidbg *debugger, const char *device, const char *name,
                        const char *expected, unsigned *failures, char *error, size_t error_size)
{
    char path[160];
    struct machine_acpi_value value;
    snprintf(path, sizeof(path), "%s.%s", device, name);
    if (machine_acpidbg_evaluate(debugger, path, NULL, &value, error, error_size) < 0)
        return -1;
    if (!value.returned)
        MACHINE_REPORT(*failures, "%s fails with %s", path, value.status);
    else if (expected && strcmp(value.string, expected))
        MACHINE_REPORT(*failures, "%s returns \"%s\" instead of \"%s\"", path, value.string,
                       expected);
    machine_acpi_value_release(&value);
    return 0;
}

/* Find the device through ADDR. Return 1 and the address, 0 when absent and -1 on error. */
static int find_id(uint64_t *address, unsigned *failures, char *error, size_t error_size)
{
    struct machine_acpidbg debugger;
    char **paths = NULL, device[128] = "";
    size_t count = 0;
    if (machine_acpidbg_open(&debugger, error, error_size) < 0)
        return -1;
    int status = machine_acpidbg_find(&debugger, "ADDR", &paths, &count, error, error_size);
    int found = 0;
    for (size_t i = 0; status == 0 && !found && i < count; ++i) {
        char path[160];
        struct machine_acpi_value value;
        snprintf(device, sizeof(device), "%s", paths[i]);
        char *dot = strrchr(device, '.');
        if (!dot)
            continue;
        *dot = '\0';
        snprintf(path, sizeof(path), "%s._CID", device);
        status = machine_acpidbg_evaluate(&debugger, path, NULL, &value, error, error_size);
        if (status < 0)
            break;
        /* ACPICA converts _CID strings to upper case. */
        found = value.returned && !strcasecmp(value.string, COUNTER);
        machine_acpi_value_release(&value);
    }
    if (status == 0 && found) {
        char path[160];
        struct machine_acpi_value value;
        snprintf(path, sizeof(path), "%s.ADDR", device);
        if (check_string(&debugger, device, "_HID", NULL, failures, error, error_size) < 0 ||
            check_string(&debugger, device, "_DDN", COUNTER, failures, error, error_size) < 0 ||
            machine_acpidbg_evaluate(&debugger, path, NULL, &value, error, error_size) < 0) {
            status = -1;
        } else {
            if (!value.returned || strcmp(value.type, "Package") || value.integer_count != 2 ||
                value.integers[0] > UINT32_MAX || value.integers[1] > UINT32_MAX) {
                MACHINE_REPORT(*failures, "%s returns %s with %zu integers instead of a Package"
                               " of two 32 bit integers", path,
                               value.returned ? value.type : value.status, value.integer_count);
                *address = 0;
            } else {
                *address = value.integers[1] << 32 | value.integers[0];
            }
            machine_acpi_value_release(&value);
        }
    }
    machine_acpidbg_paths_release(paths, count);
    machine_acpidbg_close(&debugger);
    return status < 0 ? -1 : found;
}

static int read_line(const char *entry, const char *file, char *text, size_t size)
{
    char path[96];
    snprintf(path, sizeof(path), "/sys/firmware/memmap/%.20s/%s", entry, file);
    FILE *stream = fopen(path, "re");
    if (!stream)
        return -1;
    int status = fgets(text, (int)size, stream) ? 0 : -1;
    fclose(stream);
    text[strcspn(text, "\n")] = '\0';
    return status;
}

static void check_placement(uint64_t address, unsigned *failures)
{
    if (address & 7)
        MACHINE_REPORT(*failures, "the ID at 0x%" PRIx64 " is not aligned to 8 bytes", address);
    DIR *directory = opendir("/sys/firmware/memmap");
    for (struct dirent *entry; directory && (entry = readdir(directory));) {
        char start[32], end[32], type[64];
        if (entry->d_name[0] == '.' || read_line(entry->d_name, "start", start, sizeof(start)) ||
            read_line(entry->d_name, "end", end, sizeof(end)) ||
            read_line(entry->d_name, "type", type, sizeof(type)))
            continue;
        if (address + ID_SIZE > strtoull(start, NULL, 16) &&
            address <= strtoull(end, NULL, 16) &&
            (!strcmp(type, "System RAM") || !strcmp(type, "ACPI Tables")))
            MACHINE_REPORT(*failures, "the ID at 0x%" PRIx64 " lies in a range of type %s",
                           address, type);
    }
    if (directory)
        closedir(directory);
}

static void format(const uint8_t id[ID_SIZE], char text[2 * ID_SIZE + 1])
{
    for (unsigned i = 0; i < ID_SIZE; ++i)
        snprintf(text + 2 * i, 3, "%02x", id[i]);
}

static int read_id(uint64_t address, uint8_t id[ID_SIZE], char *error, size_t error_size)
{
    return machine_phys_read(address, id, ID_SIZE, error, error_size);
}

static int reseeded(void *context)
{
    int fd = *(int *)context;
    char record[1024];
    ssize_t bytes;
    while ((bytes = read(fd, record, sizeof(record) - 1)) > 0) {
        record[bytes] = '\0';
        if (strstr(record, RESEEDED))
            return 1;
    }
    return 0;
}

static test_result_t check_restore(uint64_t address, const uint8_t before[ID_SIZE],
                                   unsigned failures)
{
    char error[MACHINE_ERROR_SIZE], text[2 * ID_SIZE + 1];
    uint8_t after[ID_SIZE];
    int buttons[MAX_BUTTONS];
    size_t count = machine_power_buttons(buttons, MAX_BUTTONS);
    if (!count)
        TINFRA("no Power Button input device receives the restore signal");
    int log = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (log < 0 || lseek(log, 0, SEEK_END) < 0)
        TINFRA("cannot follow the kernel log");
    machine_host_request("save-restore");
    if (!machine_power_button_wait(buttons, count, RESTORE_TIMEOUT_MS))
        TINFRA("the host did not signal a finished restore within 120 s");
    if (read_id(address, after, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    format(after, text);
    printf(RIG_TAG "-note ID %s after the restore\n", text);
    if (!memcmp(before, after, ID_SIZE))
        MACHINE_REPORT(failures, "the ID does not change with the restore");
    int notified = machine_wait(reseeded, &log, NOTIFY_TIMEOUT_MS);
    close(log);
    if (!notified && access("/sys/bus/acpi/drivers/vmgenid", F_OK))
        printf(RIG_TAG "-note the kernel has no vmgenid driver to observe the notification\n");
    else if (!notified)
        MACHINE_REPORT(failures, "no notification 80h follows the restore");
    return failures ? TEST_FAIL : TEST_PASS;
}

static test_result_t vm_generation_id(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE], text[2 * ID_SIZE + 1], guid[64];
    uint64_t address = 0;
    unsigned failures = 0;
    int found = find_id(&address, &failures, error, sizeof(error));
    if (found < 0)
        TINFRA("%s", error);
    if (!found)
        TSKIP("the ACPI namespace has no " COUNTER " device");
    if (!address)
        TFAIL("ADDR gives no address");
    check_placement(address, &failures);
    uint8_t first[ID_SIZE], second[ID_SIZE], zero[ID_SIZE] = {0};
    if (read_id(address, first, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    sleep(1);
    if (read_id(address, second, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    format(first, text);
    printf(RIG_TAG "-note ID %s at 0x%" PRIx64 "\n", text, address);
    if (memcmp(first, second, ID_SIZE))
        MACHINE_REPORT(failures, "the ID changes while the VM runs");
    if (!memcmp(first, zero, ID_SIZE))
        MACHINE_REPORT(failures, "the ID is zero instead of a random value");
    if (machine_parameter("guid", guid, sizeof(guid))) {
        uint8_t expected[ID_SIZE];
        if (machine_acpi_uuid(guid, expected) < 0)
            TINFRA("machine.guid is not a UUID");
        if (memcmp(first, expected, ID_SIZE))
            MACHINE_REPORT(failures, "the ID does not hold the configured %s", guid);
        return failures ? TEST_FAIL : TEST_PASS;
    }
    if (!machine_host_available()) {
        printf(RIG_TAG "-note the host cannot save and restore this VM\n");
        return failures ? TEST_FAIL : TEST_PASS;
    }
    return check_restore(address, first, failures);
}

REGISTER_MACHINE_TEST(ACPI0020, vm_generation_id,
                      "The VM Generation ID is stable and changes with a restore",
                      MACHINE_VMGENID, "How to implement");
