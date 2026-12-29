/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0006: The 16550 UART keeps its registers and loops data back.
 *
 * The PC16550D datasheet makes the scratch, line control and divisor registers
 * read write, where DLAB swaps the divisor with the data and interrupt enable
 * registers. Bits 7:4 of IER, 7:5 of MCR and 5:4 of IIR are always 0. IIR bits
 * 7:6 tell whether FCR enabled the FIFOs. In loopback mode the four modem
 * outputs appear as modem inputs with their delta bits, and a transmitted
 * character is received. The FIFO keeps 16 characters in order, FCR bit 1
 * empties it, and without a FIFO a second character replaces an unread one
 * and sets OE. Each interrupt source appears in IIR in its priority and
 * disappears after the action of Table 5. The test uses a UART other than
 * COM1 and stays in loopback mode.
 */
#include <inttypes.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/uart.h"

static unsigned failures;
static uint16_t base;

static uint8_t get(unsigned index)
{
    return machine_in8((uint16_t)(base + index));
}

static void put(unsigned index, uint8_t value)
{
    machine_out8((uint16_t)(base + index), value);
}

static void expect(const char *what, uint8_t actual, uint8_t mask, uint8_t expected)
{
    if ((actual & mask) != expected)
        MACHINE_REPORT(failures, "%s reads 0x%02x, expected 0x%02x in bits 0x%02x", what, actual,
                       expected, mask);
}

static void check_registers(void)
{
    static const uint8_t patterns[] = {0x00, 0x55, 0xaa, 0xff};
    for (unsigned i = 0; i < sizeof(patterns); ++i) {
        put(UART_SCR, patterns[i]);
        expect("the scratch register", get(UART_SCR), 0xff, patterns[i]);
        /* Bit 6 sends a break, which loopback keeps inside the UART. */
        put(UART_LCR, patterns[i]);
        expect("LCR", get(UART_LCR), 0xff, patterns[i]);
    }
    put(UART_LCR, UART_LCR_8N1);
    put(UART_IER, 0x00);
    put(UART_LCR, UART_LCR_DLAB | UART_LCR_8N1);
    put(UART_DATA, 0x34);
    put(UART_IER, 0x12);
    expect("the low divisor byte", get(UART_DATA), 0xff, 0x34);
    expect("the high divisor byte", get(UART_IER), 0xff, 0x12);
    put(UART_LCR, UART_LCR_8N1);
    expect("IER after a divisor write", get(UART_IER), 0xff, 0x00);
    put(UART_LCR, UART_LCR_DLAB | UART_LCR_8N1);
    expect("the low divisor byte after a DLAB change", get(UART_DATA), 0xff, 0x34);
    machine_uart_loopback(base, 0);
    put(UART_IER, 0xff);
    expect("IER after a write of 0xff", get(UART_IER), 0xff, 0x0f);
    put(UART_IER, 0);
    put(UART_MCR, 0xff);
    expect("MCR after a write of 0xff", get(UART_MCR), 0xff, 0x1f);
    put(UART_MCR, UART_MCR_LOOP);
    expect("IIR without FIFOs", get(UART_IIR), 0xf0, 0x00);
    put(UART_FCR, 0x01);
    expect("IIR with FIFOs", get(UART_IIR), 0xf0, 0xc0);
    put(UART_FCR, 0x00);
    expect("LSR of an idle UART", get(UART_LSR), 0xff, UART_LSR_THRE | UART_LSR_TEMT);
}

static void check_modem(void)
{
    /* DTR to DSR, RTS to CTS, OUT1 to RI and OUT2 to DCD */
    static const uint8_t outputs[] = {0x01, 0x02, 0x04, 0x08};
    static const uint8_t inputs[] = {0x20, 0x10, 0x40, 0x80};
    static const uint8_t deltas[] = {0x02, 0x01, 0x04, 0x08};
    for (unsigned i = 0; i < 4; ++i) {
        put(UART_MCR, UART_MCR_LOOP);
        (void)get(UART_MSR);
        put(UART_MCR, UART_MCR_LOOP | outputs[i]);
        uint8_t set = get(UART_MSR);
        expect("MSR after a modem output is set", set, 0xf0, inputs[i]);
        /* TERI marks only the trailing edge of RI. */
        expect("the delta bits after a modem output is set", set, 0x0f,
               outputs[i] == 0x04 ? 0 : deltas[i]);
        expect("the delta bits after a read of MSR", get(UART_MSR), 0x0f, 0);
        put(UART_MCR, UART_MCR_LOOP);
        expect("the delta bits after a modem output is cleared", get(UART_MSR), 0xff, deltas[i]);
    }
}

static void check_data(void)
{
    static const uint8_t values[] = {0x00, 0x55, 0xaa, 0xff, 0x7f};
    machine_uart_loopback(base, 0);
    for (unsigned i = 0; i < sizeof(values); ++i) {
        put(UART_DATA, values[i]);
        if (!machine_uart_wait(base, UART_LSR_DR, NULL)) {
            MACHINE_REPORT(failures, "no character returns in loopback mode");
            return;
        }
        expect("a character in loopback mode", get(UART_DATA), 0xff, values[i]);
        expect("LSR after the character was read", get(UART_LSR), UART_LSR_DR, 0);
    }
    uint8_t errors = 0;
    put(UART_DATA, 0x11);
    machine_uart_wait(base, UART_LSR_DR | UART_LSR_TEMT, &errors);
    put(UART_DATA, 0x22);
    for (unsigned i = 0; i < 100 && !(errors & UART_LSR_OE); ++i) {
        errors |= get(UART_LSR);
        usleep(100);
    }
    if (!(errors & UART_LSR_OE))
        MACHINE_REPORT(failures, "OE stays clear after a second character without a FIFO");
    expect("the receiver after an overrun", get(UART_DATA), 0xff, 0x22);
    expect("LSR after a read cleared OE", get(UART_LSR), UART_LSR_OE, 0);

    machine_uart_loopback(base, 0x01);
    for (unsigned i = 0; i < 16; ++i) {
        put(UART_DATA, (uint8_t)(0x40 + i));
        machine_uart_wait(base, UART_LSR_TEMT, NULL);
    }
    unsigned received = 0;
    while (received < 20 && machine_uart_wait(base, UART_LSR_DR, NULL)) {
        uint8_t value = get(UART_DATA);
        if (value != 0x40 + received) {
            MACHINE_REPORT(failures, "FIFO character %u reads 0x%02x instead of 0x%02x", received,
                           value, 0x40 + received);
            break;
        }
        if (++received == 16)
            break;
    }
    if (received < 16)
        MACHINE_REPORT(failures, "the FIFO returns %u of 16 characters", received);
    put(UART_DATA, 0x33);
    machine_uart_wait(base, UART_LSR_DR | UART_LSR_TEMT, NULL);
    put(UART_FCR, 0x03);
    expect("LSR after FCR emptied the receiver", get(UART_LSR), UART_LSR_DR, 0);
}

static void check_interrupts(void)
{
    machine_uart_loopback(base, 0);
    expect("IIR without interrupts", get(UART_IIR), 0x0f, 0x01);
    put(UART_IER, 0x02);
    expect("IIR with an empty transmitter", get(UART_IIR), 0x0f, 0x02);
    expect("IIR after the transmitter interrupt was read", get(UART_IIR), 0x0f, 0x01);
    put(UART_IER, 0x08);
    put(UART_MCR, UART_MCR_LOOP | 0x02);
    expect("IIR after a modem input changed", get(UART_IIR), 0x0f, 0x00);
    (void)get(UART_MSR);
    expect("IIR after MSR was read", get(UART_IIR), 0x0f, 0x01);
    put(UART_MCR, UART_MCR_LOOP);
    (void)get(UART_MSR);
    put(UART_IER, 0x05);
    put(UART_DATA, 0x61);
    machine_uart_wait(base, UART_LSR_DR | UART_LSR_TEMT, NULL);
    expect("IIR with a received character", get(UART_IIR), 0x0f, 0x04);
    put(UART_DATA, 0x62);
    usleep(5000);
    expect("IIR after an overrun", get(UART_IIR), 0x0f, 0x06);
    (void)get(UART_LSR);
    expect("IIR after LSR was read", get(UART_IIR), 0x0f, 0x04);
    (void)get(UART_DATA);
    expect("IIR after the character was read", get(UART_IIR), 0x0f, 0x01);
    put(UART_IER, 0);
}

static test_result_t uart(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    int found = machine_uart_find(&base, error, sizeof(error));
    if (found < 0)
        TINFRA("%s", error);
    if (!found)
        TSKIP("the VM has no UART besides COM1");
    printf(RIG_TAG "-note UART at port 0x%x\n", base);
    machine_uart_loopback(base, 0);
    check_registers();
    machine_uart_loopback(base, 0);
    check_modem();
    check_data();
    check_interrupts();
    machine_uart_loopback(base, 0);
    put(UART_MCR, 0);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0006, uart, "The 16550 UART keeps its registers and loops data back",
                      MACHINE_PC16550D, "8.6");
