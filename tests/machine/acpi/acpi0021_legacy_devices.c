/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0021: Boot flags announce exactly the legacy devices that exist.
 *
 * ACPI 6.6 section 5.2.9.3 tells the OS before it can read the namespace
 * which PC devices exist. The flag 8042 announces a keyboard controller at
 * ports 60h and 64h. CMOS RTC Not Present is set when no RTC exists at the
 * legacy addresses, so with the flag clear an RTC at ports 70h and 71h must
 * count seconds. Bits 15:6 are zero and other architectures leave the whole
 * field at 0. PCAT_COMPAT in section 5.2.12 announces dual 8259 controllers.
 * The test asks the keyboard controller for its configuration byte, waits
 * for the RTC seconds to change and writes the mask register of the second
 * 8259, which Linux keeps masked in APIC mode. All registers are restored.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/aml.h"
#include "machine/guest.h"

#if defined(__x86_64__)
#define PCAT_COMPAT 1u
#define KEYBOARD_DATA 0x60
#define KEYBOARD_STATUS 0x64
#define OUTPUT_FULL 0x01
#define INPUT_FULL 0x02
#define READ_CONFIGURATION 0x20
#define RTC_INDEX 0x70
#define RTC_DATA 0x71
#define PIC2_MASK 0xa1

static int in8(uint16_t port, uint32_t *value, char *error, size_t error_size)
{
    return machine_space_read(ACPI_SPACE_IO, port, 1, value, error, error_size);
}

static int out8(uint16_t port, uint32_t value, char *error, size_t error_size)
{
    return machine_space_write(ACPI_SPACE_IO, port, 1, value, error, error_size);
}

/* Each probe returns 1 when the device answers, 0 when it does not and -1 on error. */
static int keyboard(char *error, size_t error_size)
{
    uint32_t status, data;
    if (in8(KEYBOARD_STATUS, &status, error, error_size) < 0)
        return -1;
    if (status == 0xff)
        return 0;
    for (unsigned i = 0; (status & OUTPUT_FULL) && i < 32; ++i)
        if (in8(KEYBOARD_DATA, &data, error, error_size) < 0 ||
            in8(KEYBOARD_STATUS, &status, error, error_size) < 0)
            return -1;
    if (status & (OUTPUT_FULL | INPUT_FULL))
        return 0;
    if (out8(KEYBOARD_STATUS, READ_CONFIGURATION, error, error_size) < 0)
        return -1;
    for (unsigned i = 0; i < 100; ++i) {
        if (in8(KEYBOARD_STATUS, &status, error, error_size) < 0)
            return -1;
        if (status & OUTPUT_FULL)
            return in8(KEYBOARD_DATA, &data, error, error_size) < 0 ? -1 : 1;
        usleep(1000);
    }
    return 0;
}

static int rtc(char *error, size_t error_size)
{
    uint32_t first, now;
    if (out8(RTC_INDEX, 0, error, error_size) < 0 || in8(RTC_DATA, &first, error, error_size) < 0)
        return -1;
    for (unsigned i = 0; i < 300; ++i) {
        usleep(10000);
        if (out8(RTC_INDEX, 0, error, error_size) < 0 ||
            in8(RTC_DATA, &now, error, error_size) < 0)
            return -1;
        if (now != first)
            return 1;
    }
    return 0;
}

static int pic(char *error, size_t error_size)
{
    uint32_t mask, ones, pattern;
    if (in8(PIC2_MASK, &mask, error, error_size) < 0 ||
        out8(PIC2_MASK, 0xff, error, error_size) < 0 ||
        in8(PIC2_MASK, &ones, error, error_size) < 0 ||
        out8(PIC2_MASK, 0xf7, error, error_size) < 0 ||
        in8(PIC2_MASK, &pattern, error, error_size) < 0 ||
        out8(PIC2_MASK, mask, error, error_size) < 0)
        return -1;
    return ones == 0xff && pattern == 0xf7;
}

static int pcat(int *announced, char *error, size_t error_size)
{
    size_t size;
    uint8_t *madt = machine_acpi_sysfs_table("APIC", &size, error, error_size);
    uint32_t flags = 0;
    if (!madt)
        return -1;
    if (size >= ACPI_MADT_ENTRIES)
        memcpy(&flags, madt + 40, sizeof(flags));
    free(madt);
    *announced = !!(flags & PCAT_COMPAT);
    return 0;
}

static int check_devices(const struct machine_fadt *fadt, unsigned *failures, char *error,
                         size_t error_size)
{
    int compatible = 0, has_keyboard = keyboard(error, error_size);
    int has_rtc = has_keyboard < 0 ? -1 : rtc(error, error_size);
    int has_pic = has_rtc < 0 ? -1 : pic(error, error_size);
    if (has_pic < 0 || pcat(&compatible, error, error_size) < 0)
        return -1;
    int announces_keyboard = !!(fadt->boot_flags & ACPI_BOOT_8042);
    int announces_rtc = !(fadt->boot_flags & ACPI_BOOT_NO_CMOS_RTC);
    printf(RIG_TAG "-note keyboard controller %d, RTC %d, 8259 %d, boot flags 0x%04x\n",
           has_keyboard, has_rtc, has_pic, fadt->boot_flags);
    if (announces_keyboard != has_keyboard)
        MACHINE_REPORT(*failures, "the FADT flag 8042 is %d, but a keyboard controller %s",
                       announces_keyboard, has_keyboard ? "answers" : "does not answer");
    if (announces_rtc != has_rtc)
        MACHINE_REPORT(*failures, "CMOS RTC Not Present is %d, but the RTC seconds %s",
                       !announces_rtc, has_rtc ? "advance" : "do not advance");
    if (compatible != has_pic)
        MACHINE_REPORT(*failures, "PCAT_COMPAT is %d, but the second 8259 %s", compatible,
                       has_pic ? "answers" : "does not answer");
    return 0;
}
#endif

static test_result_t legacy_devices(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
#if defined(__x86_64__)
    if (fadt.boot_flags & ACPI_BOOT_RESERVED)
        MACHINE_REPORT(failures, "IAPC_BOOT_ARCH 0x%04x sets reserved bits", fadt.boot_flags);
    if (check_devices(&fadt, &failures, error, sizeof(error)) < 0)
        TINFRA("%s", error);
#else
    if (fadt.boot_flags)
        MACHINE_REPORT(failures, "IAPC_BOOT_ARCH is 0x%04x outside an IA-PC platform",
                       fadt.boot_flags);
#endif
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0021, legacy_devices,
                      "Boot flags announce exactly the legacy devices that exist",
                      MACHINE_ACPI_6_6, "5.2.9.3");
