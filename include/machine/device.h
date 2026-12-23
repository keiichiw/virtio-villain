/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_DEVICE_H
#define MACHINE_DEVICE_H

#include <stddef.h>
#include <stdint.h>
#include "machine/acpidbg.h"
#include "machine/resource.h"

#define MACHINE_DEVICE_IDS 8
#define MACHINE_DEVICE_RESOURCES 32
/* ACPI 6.6 section 6.3.7. A device without _STA has all of these bits set. */
#define ACPI_STA_PRESENT 0x1
#define ACPI_STA_ENABLED 0x2
#define ACPI_STA_DEFAULT 0xf

/* An ACPI namespace device with a _HID. */
struct machine_acpi_device {
    char path[128];
    /* _HID and then every _CID, EISA IDs as text such as PNP0C80 */
    char ids[MACHINE_DEVICE_IDS][16];
    size_t id_count;
    /* _UID as Integer, or as String when uid_text is not empty */
    int has_uid;
    uint64_t uid;
    char uid_text[64];
    int has_address;
    uint64_t status;
    /* Decoded _CRS, or a count of -1 without one or when it does not decode */
    struct machine_resource resources[MACHINE_DEVICE_RESOURCES];
    int resource_count;
};

int machine_acpi_devices(struct machine_acpidbg *debugger, struct machine_acpi_device **devices,
                         size_t *count, char *error, size_t error_size);
/* Return 1 when _HID or a _CID of device is id. */
int machine_acpi_device_is(const struct machine_acpi_device *device, const char *id);
/* Decode a compressed EISA ID, ACPI 6.6 section 19.3.4. text holds 8 bytes. */
void machine_eisa_id(uint32_t value, char text[8]);

#endif
