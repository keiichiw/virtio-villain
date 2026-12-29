/* SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <unistd.h>
#include "machine/uart.h"

int machine_uart_find(uint16_t *base, char *error, size_t error_size)
{
    static const uint16_t ports[] = {0x2f8, 0x3e8, 0x2e8};
    for (size_t i = 0; i < sizeof(ports) / sizeof(ports[0]); ++i) {
        int enabled = machine_ports_enable(ports[i], 8, error, error_size);
        if (enabled <= 0)
            return enabled;
        uint16_t scratch = (uint16_t)(ports[i] + UART_SCR);
        machine_out8(scratch, 0x5a);
        uint8_t first = machine_in8(scratch);
        machine_out8(scratch, 0xa5);
        if (first == 0x5a && machine_in8(scratch) == 0xa5) {
            *base = ports[i];
            return 1;
        }
    }
    return 0;
}

void machine_uart_loopback(uint16_t base, uint8_t fifo)
{
    machine_out8((uint16_t)(base + UART_LCR), UART_LCR_8N1);
    machine_out8((uint16_t)(base + UART_IER), 0);
    machine_out8((uint16_t)(base + UART_LCR), UART_LCR_DLAB | UART_LCR_8N1);
    machine_out8((uint16_t)(base + UART_DATA), 1);
    machine_out8((uint16_t)(base + UART_IER), 0);
    machine_out8((uint16_t)(base + UART_LCR), UART_LCR_8N1);
    machine_out8((uint16_t)(base + UART_MCR), UART_MCR_LOOP);
    machine_out8((uint16_t)(base + UART_FCR), 0x07);
    machine_out8((uint16_t)(base + UART_FCR), fifo);
    for (unsigned i = 0; i < 32 && (machine_in8((uint16_t)(base + UART_LSR)) & UART_LSR_DR); ++i)
        (void)machine_in8((uint16_t)(base + UART_DATA));
    (void)machine_in8((uint16_t)(base + UART_IIR));
    (void)machine_in8((uint16_t)(base + UART_MSR));
}

int machine_uart_wait(uint16_t base, uint8_t bits, uint8_t *errors)
{
    for (int64_t start = machine_now_ns(); machine_now_ns() - start < 100000000;) {
        uint8_t status = machine_in8((uint16_t)(base + UART_LSR));
        if (errors)
            *errors |= status & 0x1e;
        if ((status & bits) == bits)
            return 1;
        usleep(20);
    }
    return 0;
}
