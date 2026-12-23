/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PL0005: The PL011 UART keeps its registers and loops data back.
 *
 * The Arm PL011 manual DDI 0183 defines the registers in section 3.3. The
 * baud rate, line control, FIFO level, interrupt mask and DMA control
 * registers hold their defined bits. Loopback Enable in UARTCR feeds the
 * transmitter and the modem outputs back to the receiver and the modem
 * inputs, section 2.4.3. The receive FIFO keeps 16 characters, or 32 from
 * revision r1p5 on, in their order. One more character sets the overrun
 * error in UARTRSR and UARTRIS, and a write to UARTECR clears it in UARTRSR.
 * The masked interrupt status is the raw status with the mask, and UARTICR
 * clears an interrupt. The test uses a UART that does not carry the console.
 */
#include <inttypes.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/primecell.h"

#define UART_PART 0x011
#define UART_DR 0x000
#define UART_RSR 0x004
#define UART_FR 0x018
#define FR_CTS 0x001u
#define FR_DSR 0x002u
#define FR_DCD 0x004u
#define FR_RXFE 0x010u
#define FR_RXFF 0x040u
#define FR_TXFE 0x080u
#define FR_RI 0x100u
#define UART_IBRD 0x024
#define UART_FBRD 0x028
#define UART_LCRH 0x02c
#define LCRH_FIFO 0x10u
#define LCRH_8BIT 0x60u
#define UART_CR 0x030
#define CR_LOOPBACK 0x0381u
#define CR_DTR 0x0400u
#define CR_RTS 0x0800u
#define CR_OUT1 0x1000u
#define CR_OUT2 0x2000u
#define UART_IFLS 0x034
#define UART_IMSC 0x038
#define UART_RIS 0x03c
#define UART_MIS 0x040
#define UART_ICR 0x044
#define UART_DMACR 0x048
#define INT_RX 0x010u
#define INT_OE 0x400u
#define ERROR_OVERRUN 0x8u
#define ALL_INTERRUPTS 0x7ffu

static struct machine_primecell uart;
static unsigned failures;

static uint32_t get(unsigned offset)
{
    return machine_primecell_read(&uart, offset);
}

static void put(unsigned offset, uint32_t value)
{
    machine_primecell_write(&uart, offset, value);
}

static void setup(uint32_t line, uint32_t control)
{
    put(UART_CR, 0);
    put(UART_LCRH, 0);
    while (!(get(UART_FR) & FR_RXFE))
        (void)get(UART_DR);
    put(UART_IMSC, 0);
    put(UART_IBRD, 1);
    put(UART_FBRD, 0);
    put(UART_LCRH, line);
    put(UART_RSR, 0);
    put(UART_ICR, ALL_INTERRUPTS);
    put(UART_CR, control);
}

/* Wait up to 100 ms until the flags of mask equal value. */
static int flags(uint32_t mask, uint32_t value)
{
    for (unsigned waited = 0; waited < 100; ++waited) {
        if ((get(UART_FR) & mask) == value)
            return 1;
        usleep(1000);
    }
    return 0;
}

static void check_registers(void)
{
    static const struct {
        const char *name;
        unsigned offset;
        uint32_t mask;
    } registers[] = {{"UARTIBRD", UART_IBRD, 0xffff}, {"UARTFBRD", UART_FBRD, 0x3f},
                     {"UARTLCR_H", UART_LCRH, 0xff},  {"UARTIFLS", UART_IFLS, 0x3f},
                     {"UARTIMSC", UART_IMSC, 0x7ff},  {"UARTDMACR", UART_DMACR, 0x7}};
    put(UART_CR, 0);
    for (size_t i = 0; i < sizeof(registers) / sizeof(registers[0]); ++i) {
        uint32_t saved = get(registers[i].offset);
        for (unsigned step = 0; step < 2; ++step) {
            uint32_t value = (step ? 0xaaaaaaaa : 0x55555555) & registers[i].mask;
            put(registers[i].offset, value);
            uint32_t actual = get(registers[i].offset) & registers[i].mask;
            if (actual != value)
                MACHINE_REPORT(failures, "%s reads 0x%" PRIx32 " after a write of 0x%" PRIx32,
                               registers[i].name, actual, value);
        }
        put(registers[i].offset, saved);
    }
}

static void check_modem(void)
{
    static const struct {
        const char *name;
        uint32_t output, input;
    } lines[] = {{"RTS to CTS", CR_RTS, FR_CTS}, {"DTR to DSR", CR_DTR, FR_DSR},
                 {"Out1 to DCD", CR_OUT1, FR_DCD}, {"Out2 to RI", CR_OUT2, FR_RI}};
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i) {
        setup(LCRH_8BIT, CR_LOOPBACK);
        int inactive = flags(lines[i].input, 0);
        put(UART_CR, CR_LOOPBACK | lines[i].output);
        int active = flags(lines[i].input, lines[i].input);
        if (!inactive || !active)
            MACHINE_REPORT(failures, "loopback of %s does not follow the output, UARTFR reads"
                           " 0x%03" PRIx32, lines[i].name, get(UART_FR));
    }
}

static void check_fifo(unsigned depth, uint32_t line)
{
    setup(line, CR_LOOPBACK);
    if (!flags(FR_RXFE | FR_TXFE, FR_RXFE | FR_TXFE))
        MACHINE_REPORT(failures, "UARTFR reads 0x%03" PRIx32 " with empty FIFOs", get(UART_FR));
    for (unsigned i = 0; i < depth; ++i) {
        put(UART_DR, 0x41 + i);
        flags(FR_TXFE, FR_TXFE);
    }
    usleep(10000);
    uint32_t raw = get(UART_RIS), errors = get(UART_RSR);
    if (!flags(FR_RXFF, FR_RXFF) || (raw & INT_OE) || errors)
        MACHINE_REPORT(failures, "after %u characters UARTFR reads 0x%03" PRIx32 ", UARTRIS 0x%03"
                       PRIx32 " and UARTRSR 0x%" PRIx32, depth, get(UART_FR), raw, errors);
    if (!(raw & INT_RX))
        MACHINE_REPORT(failures, "no receive interrupt is pending after %u characters", depth);
    put(UART_IMSC, INT_RX);
    if (get(UART_MIS) != (get(UART_RIS) & INT_RX))
        MACHINE_REPORT(failures, "UARTMIS reads 0x%03" PRIx32 " with UARTRIS 0x%03" PRIx32
                       " and UARTIMSC 0x010", get(UART_MIS), get(UART_RIS));
    put(UART_IMSC, 0);
    put(UART_DR, 0x7e);
    flags(FR_TXFE, FR_TXFE);
    usleep(10000);
    raw = get(UART_RIS);
    if (!(raw & INT_OE))
        MACHINE_REPORT(failures, "character %u sets no overrun interrupt, UARTRIS reads 0x%03"
                       PRIx32, depth + 1, raw);
    for (unsigned i = 0; i < depth; ++i) {
        uint32_t value = get(UART_DR) & 0xff;
        if (value != ((0x41 + i) & 0xff))
            MACHINE_REPORT(failures, "character %u of %u reads 0x%02" PRIx32 ", expected 0x%02x",
                           i, depth, value, (0x41 + i) & 0xff);
    }
    if (!flags(FR_RXFE, FR_RXFE))
        MACHINE_REPORT(failures, "the receiver holds more than %u characters", depth);
    put(UART_RSR, 0);
    put(UART_ICR, ALL_INTERRUPTS);
    raw = get(UART_RIS);
    if ((get(UART_RSR) & ERROR_OVERRUN) || (raw & (INT_OE | INT_RX)))
        MACHINE_REPORT(failures, "UARTRSR reads 0x%" PRIx32 " and UARTRIS 0x%03" PRIx32
                       " after both were cleared", get(UART_RSR), raw);
}

static test_result_t uart_registers(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    uint64_t console = machine_console_address();
    if (!console)
        TSKIP("the console is no memory mapped UART");
    int count = machine_primecell_find(UART_PART, "ARMH0011", console, &uart, 1, error,
                                       sizeof(error));
    if (count < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the VM has no PL011 UART besides the console");
    unsigned revision = uart.id >> 20 & 0xf;
    unsigned depth = revision >= 3 ? 32 : 16;
    printf(RIG_TAG "-note PL011 at 0x%" PRIx64 " with peripheral ID 0x%08" PRIx32 " and %u"
           " characters\n", uart.address, uart.id, depth);
    uint32_t control = get(UART_CR), line = get(UART_LCRH);
    check_registers();
    check_modem();
    check_fifo(depth, LCRH_8BIT | LCRH_FIFO);
    check_fifo(1, LCRH_8BIT);
    setup(line, control);
    machine_primecell_release(&uart, 1);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PL0005, uart_registers,
                      "The PL011 UART keeps its registers and loops data back",
                      MACHINE_PL011, "3.3");
