/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0009: The ISA DMA controllers keep their channel registers.
 *
 * OSDev describes the two 8237 controllers of the PC. Address and count
 * registers take two bytes through one port, and a flip flop selects the low
 * or the high one. A write to the flip flop reset port starts again with the
 * low byte. The page registers hold eight more address bits. A master reset
 * masks every channel. The test uses channels 1 to 3 and 5 to 7 while they
 * are masked, so nothing is transferred. It then writes every mode and
 * request to masked channels and expects the registers to work afterwards.
 */
#include <inttypes.h>
#include "machine/guest.h"
#include "machine/legacy.h"

struct controller {
    uint16_t first, step, mask, mode, request, flip_flop, reset;
};

static const struct controller controllers[2] = {
    {0x00, 1, 0x0a, 0x0b, 0x09, 0x0c, 0x0d},
    {0xc0, 2, 0xd4, 0xd6, 0xd2, 0xd8, 0xda},
};
/* Page register of each channel */
static const uint16_t pages[8] = {0x87, 0x83, 0x81, 0x82, 0x8f, 0x8b, 0x89, 0x8a};

static unsigned failures;

static uint16_t register_port(unsigned channel, int count)
{
    const struct controller *controller = &controllers[channel / 4];
    return (uint16_t)(controller->first + controller->step * (channel % 4 * 2 + (count ? 1 : 0)));
}

static void write_pair(unsigned channel, int count, uint16_t value)
{
    machine_out8(controllers[channel / 4].flip_flop, 0);
    machine_out8(register_port(channel, count), (uint8_t)value);
    machine_out8(register_port(channel, count), (uint8_t)(value >> 8));
}

static uint16_t read_pair(unsigned channel, int count)
{
    machine_out8(controllers[channel / 4].flip_flop, 0);
    uint8_t low = machine_in8(register_port(channel, count));
    return (uint16_t)(low | machine_in8(register_port(channel, count)) << 8);
}

static int usable(unsigned channel)
{
    /* Channel 0 refreshed memory once and channel 4 joins the controllers. */
    return channel % 4 != 0;
}

static void check_channels(void)
{
    static const uint16_t patterns[] = {0x1234, 0xa55a, 0x0000, 0xffff};
    for (unsigned channel = 0; channel < 8; ++channel) {
        if (!usable(channel))
            continue;
        for (unsigned i = 0; i < 4; ++i)
            for (int count = 0; count < 2; ++count) {
                write_pair(channel, count, patterns[i]);
                uint16_t value = read_pair(channel, count);
                if (value != patterns[i])
                    MACHINE_REPORT(failures, "channel %u %s reads 0x%04x after a write of 0x%04x",
                                   channel, count ? "count" : "address", value, patterns[i]);
            }
        uint8_t original = machine_in8(pages[channel]);
        machine_out8(pages[channel], 0x5a);
        uint8_t page = machine_in8(pages[channel]);
        machine_out8(pages[channel], original);
        if (page != 0x5a)
            MACHINE_REPORT(failures, "the page register of channel %u reads 0x%02x after a write"
                           " of 0x5a", channel, page);
    }
}

static void check_flip_flop(void)
{
    write_pair(1, 0, 0x1234);
    machine_out8(controllers[0].flip_flop, 0);
    (void)machine_in8(register_port(1, 0));
    machine_out8(controllers[0].flip_flop, 0);
    uint8_t low = machine_in8(register_port(1, 0));
    if (low != 0x34)
        MACHINE_REPORT(failures, "the address reads 0x%02x after a flip flop reset instead of the"
                       " low byte 0x34", low);
}

static void abuse(void)
{
    for (unsigned controller = 0; controller < 2; ++controller)
        for (unsigned value = 0; value < 256; ++value) {
            /* Channel 4 stays in cascade mode, and no request targets it. */
            if (controller && !(value & 3))
                continue;
            machine_out8(controllers[controller].mask, (uint8_t)(4 | (value & 3)));
            machine_out8(controllers[controller].mode, (uint8_t)value);
            machine_out8(controllers[controller].request, (uint8_t)(value & 7));
            machine_out8(controllers[controller].request, (uint8_t)(value & 3));
            (void)machine_in8((uint16_t)(controllers[controller].first +
                                         8 * controllers[controller].step));
        }
}

static test_result_t isa_dma(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    int ports = machine_ports_enable(0x00, 0x10, error, sizeof(error));
    if (ports > 0)
        ports = machine_ports_enable(0x81, 0x0f, error, sizeof(error));
    if (ports > 0)
        ports = machine_ports_enable(0xc0, 0x20, error, sizeof(error));
    if (ports < 0)
        TINFRA("%s", error);
    if (ports) {
        write_pair(1, 0, 0x5aa5);
        ports = read_pair(1, 0) == 0x5aa5;
    }
    if (!ports)
        TSKIP("the VM has no ISA DMA controllers");
    for (unsigned controller = 0; controller < 2; ++controller) {
        machine_out8(controllers[controller].reset, 0);
        for (unsigned channel = 0; channel < 4; ++channel)
            machine_out8(controllers[controller].mask, (uint8_t)(4 | channel));
    }
    check_channels();
    check_flip_flop();
    abuse();
    check_channels();
    for (unsigned controller = 0; controller < 2; ++controller)
        machine_out8(controllers[controller].reset, 0);
    /* Channel 4 in cascade mode, as PC firmware leaves it */
    machine_out8(controllers[1].mode, 0xc0);
    machine_out8(controllers[1].mask, 0x00);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0009, isa_dma, "The ISA DMA controllers keep their channel registers",
                      MACHINE_OSDEV, "ISA DMA");
