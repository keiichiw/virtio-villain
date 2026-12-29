/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0008: The keyboard controller answers its commands.
 *
 * OSDev describes the 8042 controller of the PC. Status bit 0 tells that the
 * output buffer at port 60h holds a byte and bit 1 that the input buffer is
 * full. Command AAh returns 55h, and ABh and A9h return 00h when the ports
 * work. Commands 20h and 60h read and write the configuration byte. ADh and
 * A7h set its bits 4 and 5, which disable a port, and AEh and A8h clear them.
 * D2h puts a byte into the output buffer as if the first port sent it, and
 * D3h does the same for the second port with status bit 5 set. The FADT flag
 * 8042 announces the controller. Without that flag a stub may exist for the
 * reset command FEh. The test then sends every other command that does not
 * reset the PC and only expects the VMM to survive.
 */
#include <inttypes.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/legacy.h"

#define DATA 0x60
#define STATUS 0x64
#define OUTPUT_FULL 0x01
#define INPUT_FULL 0x02
#define SECOND_PORT 0x20
#define TIMEOUT_NS 200000000LL

static unsigned failures;

static int wait_status(uint8_t mask, uint8_t value)
{
    for (int64_t start = machine_now_ns(); machine_now_ns() - start < TIMEOUT_NS;) {
        if ((machine_in8(STATUS) & mask) == value)
            return 1;
        usleep(50);
    }
    return 0;
}

static void drain(void)
{
    for (unsigned i = 0; i < 64 && (machine_in8(STATUS) & OUTPUT_FULL); ++i)
        (void)machine_in8(DATA);
}

static void command(uint8_t value)
{
    wait_status(INPUT_FULL, 0);
    machine_out8(STATUS, value);
}

static void parameter(uint8_t value)
{
    wait_status(INPUT_FULL, 0);
    machine_out8(DATA, value);
}

/* Return the answer or -1 when none arrives. */
static int answer(uint8_t *status)
{
    if (!wait_status(OUTPUT_FULL, OUTPUT_FULL))
        return -1;
    *status = machine_in8(STATUS);
    return machine_in8(DATA);
}

static void expect(uint8_t code, int expected)
{
    uint8_t status = 0;
    drain();
    command(code);
    int value = answer(&status);
    if (value != expected)
        MACHINE_REPORT(failures, "command %02Xh returns %d instead of 0x%02x", code, value,
                       expected);
}

static int configuration(void)
{
    uint8_t status;
    drain();
    command(0x20);
    return answer(&status);
}

static void set_configuration(uint8_t value)
{
    command(0x60);
    parameter(value);
    wait_status(INPUT_FULL, 0);
}

static void check_controller(void)
{
    drain();
    int original = configuration();
    if (original < 0) {
        MACHINE_REPORT(failures, "command 20h returns no configuration byte");
        return;
    }
    expect(0xaa, 0x55);
    expect(0xab, 0x00);
    expect(0xa9, 0x00);
    static const uint8_t patterns[] = {0x30, 0x34, 0x74};
    for (unsigned i = 0; i < sizeof(patterns); ++i) {
        set_configuration(patterns[i]);
        int value = configuration();
        if (value != patterns[i])
            MACHINE_REPORT(failures, "the configuration byte reads %d after a write of 0x%02x",
                           value, patterns[i]);
    }
    static const struct {
        uint8_t code, bit, set;
    } ports[] = {{0xad, 0x10, 1}, {0xae, 0x10, 0}, {0xa7, 0x20, 1}, {0xa8, 0x20, 0}};
    set_configuration(0x00);
    for (unsigned i = 0; i < 4; ++i) {
        command(ports[i].code);
        int value = configuration();
        if (value < 0 || !!(value & ports[i].bit) != ports[i].set)
            MACHINE_REPORT(failures, "the configuration byte reads %d after command %02Xh", value,
                           ports[i].code);
    }
    static const struct {
        uint8_t code, value, status;
    } outputs[] = {{0xd2, 0x5a, 0}, {0xd3, 0xa5, SECOND_PORT}};
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t status = 0;
        drain();
        command(outputs[i].code);
        parameter(outputs[i].value);
        int value = answer(&status);
        if (value != outputs[i].value || (status & SECOND_PORT) != outputs[i].status)
            MACHINE_REPORT(failures, "command %02Xh returns %d with status 0x%02x instead of"
                           " 0x%02x", outputs[i].code, value, status, outputs[i].value);
    }
    set_configuration((uint8_t)original);
}

/* D1h writes the output port with the reset line, and F0h to FFh pulse it. */
static int resets(unsigned code)
{
    return code == 0xd1 || code >= 0xf0;
}

static void abuse(void)
{
    for (unsigned round = 0; round < 4; ++round)
        for (unsigned code = 0; code < 256; ++code) {
            if (resets(code))
                continue;
            machine_out8(STATUS, (uint8_t)code);
            if (round & 1)
                machine_out8(DATA, (uint8_t)(code * 3));
            (void)machine_in8(STATUS);
            (void)machine_in8(DATA);
        }
    drain();
}

static test_result_t i8042(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    int ports = machine_ports_enable(DATA, 1, error, sizeof(error));
    if (ports > 0)
        ports = machine_ports_enable(STATUS, 1, error, sizeof(error));
    if (ports < 0 || machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (!ports || (!(fadt.boot_flags & ACPI_BOOT_8042) && machine_in8(STATUS) == 0xff))
        TSKIP("the VM has no keyboard controller");
    int announced = !!(fadt.boot_flags & ACPI_BOOT_8042);
    printf(RIG_TAG "-note status 0x%02x, the FADT %s a controller\n", machine_in8(STATUS),
           announced ? "announces" : "does not announce");
    if (announced)
        check_controller();
    abuse();
    if (announced) {
        /* The abuse may have left the controller in the middle of a command. */
        parameter(0);
        drain();
        expect(0xaa, 0x55);
        set_configuration(0x30);
    }
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0008, i8042, "The keyboard controller answers its commands",
                      MACHINE_OSDEV, "8042 PS/2 Controller");
