/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0001: The 8259A controllers initialize, latch and end an interrupt.
 *
 * The 8259A datasheet clears the Interrupt Mask Register when ICW1 starts an
 * initialization and sets the status read to the IRR. OCW1 then holds any mask
 * and reads back at the odd port. An edge on an input sets its IRR bit even
 * while the mask is set. The Poll command acts as an acknowledge. The next
 * read returns bit 7 and the level, sets the ISR bit and resets the IRR bit. A
 * poll without a request returns bit 7 clear. A non specific EOI resets the
 * highest ISR bit and a specific EOI the named one. Counter 0 of the 8254 in
 * mode 0 raises input 0 on a PC. Without that wiring the acknowledge is not
 * tested. Linux does not deliver interrupts from the controllers in APIC mode,
 * so the test can acknowledge the request itself.
 */
#include <inttypes.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/legacy.h"

#define PULSE_COUNT 1193
#define PULSE_US 20000

static unsigned failures;

static uint8_t read_register(uint8_t command)
{
    machine_out8(PIC1_COMMAND, command);
    return machine_in8(PIC1_COMMAND);
}

static void check_masks(void)
{
    static const uint8_t patterns[] = {0x00, 0x55, 0xaa, 0xff};
    static const uint16_t ports[] = {PIC1_DATA, PIC2_DATA};
    for (unsigned p = 0; p < 2; ++p) {
        uint8_t original = machine_in8(ports[p]);
        for (unsigned i = 0; i < sizeof(patterns); ++i) {
            machine_out8(ports[p], patterns[i]);
            uint8_t value = machine_in8(ports[p]);
            if (value != patterns[i])
                MACHINE_REPORT(failures, "the mask at port 0x%02x reads 0x%02x after a write of"
                               " 0x%02x", ports[p], value, patterns[i]);
        }
        machine_out8(ports[p], original);
    }
}

static void initialize(uint16_t command, uint8_t vector, uint8_t cascade)
{
    machine_out8(command, PIC_ICW1);
    machine_out8((uint16_t)(command + 1), vector);
    machine_out8((uint16_t)(command + 1), cascade);
    machine_out8((uint16_t)(command + 1), PIC_ICW4_8086);
}

static void check_initialization(void)
{
    machine_out8(PIC1_DATA, 0xa5);
    machine_out8(PIC2_DATA, 0x5a);
    initialize(PIC1_COMMAND, 0x30, 4);
    uint8_t first = machine_in8(PIC1_DATA);
    machine_out8(PIC1_DATA, 0xff);
    initialize(PIC2_COMMAND, 0x38, 2);
    uint8_t second = machine_in8(PIC2_DATA);
    machine_out8(PIC2_DATA, 0xff);
    if (first || second)
        MACHINE_REPORT(failures, "the masks read 0x%02x and 0x%02x after an initialization,"
                       " which clears them", first, second);
}

static void pulse(void)
{
    machine_pit_program(0, 0, PULSE_COUNT);
    usleep(PULSE_US);
}

static void acknowledge(const char *end, uint8_t command)
{
    machine_out8(PIC1_DATA, 0xff);
    pulse();
    uint8_t irr = read_register(PIC_READ_IRR), isr = read_register(PIC_READ_ISR);
    if (!(irr & 1)) {
        printf(RIG_TAG "-note counter 0 of the 8254 raises no request on input 0, IRR 0x%02x\n",
               irr);
        return;
    }
    if (isr & 1)
        MACHINE_REPORT(failures, "ISR reads 0x%02x before any acknowledge", isr);
    uint8_t masked = read_register(PIC_POLL);
    if (masked & 0x80)
        MACHINE_REPORT(failures, "a poll returns 0x%02x although every input is masked", masked);
    machine_out8(PIC1_DATA, 0xfe);
    uint8_t poll = read_register(PIC_POLL);
    if ((poll & 0x87) != 0x80)
        MACHINE_REPORT(failures, "a poll returns 0x%02x for a request on input 0", poll);
    irr = read_register(PIC_READ_IRR);
    isr = read_register(PIC_READ_ISR);
    if ((irr & 1) || !(isr & 1))
        MACHINE_REPORT(failures, "IRR 0x%02x and ISR 0x%02x after the acknowledge, expected only"
                       " ISR bit 0", irr, isr);
    machine_out8(PIC1_COMMAND, command);
    isr = read_register(PIC_READ_ISR);
    if (isr & 1)
        MACHINE_REPORT(failures, "ISR reads 0x%02x after a %s EOI", isr, end);
    machine_out8(PIC1_DATA, 0xff);
}

static test_result_t pic(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    int present = machine_pic_open(error, sizeof(error));
    int timer = present > 0 ? machine_pit_open(error, sizeof(error)) : 0;
    if (present < 0 || timer < 0)
        TINFRA("%s", error);
    if (!present)
        TSKIP("the VM has no 8259A controllers");
    struct machine_pic_masks masks = machine_pic_masks();
    check_masks();
    check_initialization();
    if (read_register(PIC_POLL) & 0x80)
        MACHINE_REPORT(failures, "a poll reports a request right after the initialization");
    if (timer) {
        acknowledge("non specific", PIC_EOI);
        acknowledge("specific", 0x60);
        machine_pit_shutdown();
    } else {
        printf(RIG_TAG "-note no 8254 raises an interrupt input\n");
    }
    machine_pic_setup(masks);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0001, pic,
                      "The 8259A controllers initialize, latch and end an interrupt",
                      MACHINE_8259A, "Programming the 8259A");
