/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PL0003: The PL061 GPIO keeps its registers and detects levels.
 *
 * The Arm PL061 manual DDI 0190 defines the registers in section 3.3. The
 * direction, interrupt sense, both edges, event, mask and mode control
 * registers hold 8 bits. Address bits 9:2 of a Data Register access select
 * the pins that it reads or writes, section 2.1.2. An output pin returns its
 * last written value. A pin that detects levels sets its raw interrupt
 * status when it has the level that the event register selects, and the
 * masked status follows only with the mask bit set. The Interrupt Clear
 * Register clears the edge logic and leaves an active level pending. The
 * test restores all registers.
 */
#include <inttypes.h>
#include "machine/guest.h"
#include "machine/primecell.h"

#define GPIO_PART 0x061
#define GPIO_DATA(pins) ((unsigned)(pins) << 2)
#define GPIO_DIR 0x400
#define GPIO_IS 0x404
#define GPIO_IBE 0x408
#define GPIO_IEV 0x40c
#define GPIO_IE 0x410
#define GPIO_RIS 0x414
#define GPIO_MIS 0x418
#define GPIO_IC 0x41c
#define GPIO_AFSEL 0x420
#define ALL 0xffu

static const struct {
    const char *name;
    unsigned offset;
} registers[] = {{"GPIODIR", GPIO_DIR}, {"GPIOIS", GPIO_IS},   {"GPIOIBE", GPIO_IBE},
                 {"GPIOIEV", GPIO_IEV}, {"GPIOIE", GPIO_IE},   {"GPIOAFSEL", GPIO_AFSEL}};
#define REGISTERS (sizeof(registers) / sizeof(registers[0]))

static struct machine_primecell gpio;
static unsigned failures;

static uint32_t get(unsigned offset)
{
    return machine_primecell_read(&gpio, offset);
}

static void put(unsigned offset, uint32_t value)
{
    machine_primecell_write(&gpio, offset, value);
}

static void check_registers(void)
{
    static const uint32_t values[] = {0xa5, 0x5a, 0xffffffff, 0};
    for (size_t i = 0; i < REGISTERS; ++i)
        for (size_t v = 0; v < sizeof(values) / sizeof(values[0]); ++v) {
            put(registers[i].offset, values[v]);
            uint32_t actual = get(registers[i].offset);
            if (actual != (values[v] & ALL))
                MACHINE_REPORT(failures, "%s reads 0x%02" PRIx32 " after a write of 0x%02" PRIx32,
                               registers[i].name, actual, values[v]);
        }
}

static void check_data(void)
{
    put(GPIO_DIR, ALL);
    put(GPIO_DATA(ALL), 0x5a);
    uint32_t whole = get(GPIO_DATA(ALL));
    put(GPIO_DATA(0x0f), 0xff);
    uint32_t low = get(GPIO_DATA(ALL)), high = get(GPIO_DATA(0xf0)), none = get(GPIO_DATA(0));
    put(GPIO_DATA(0), 0xff);
    uint32_t unchanged = get(GPIO_DATA(ALL));
    if (whole != 0x5a || low != 0x5f || high != 0x50 || none || unchanged != 0x5f)
        MACHINE_REPORT(failures, "GPIODATA reads %02" PRIx32 " %02" PRIx32 " %02" PRIx32 " %02"
                       PRIx32 " %02" PRIx32 " through its masks, expected 5a 5f 50 00 5f", whole,
                       low, high, none, unchanged);
    put(GPIO_DATA(ALL), 0);
    put(GPIO_DIR, 0);
}

static void check_levels(void)
{
    uint32_t pins = get(GPIO_DATA(ALL)) & ALL;
    printf(RIG_TAG "-note the input pins read 0x%02" PRIx32 "\n", pins);
    put(GPIO_IE, 0);
    put(GPIO_IBE, 0);
    put(GPIO_IS, ALL);
    put(GPIO_IEV, ~pins & ALL);
    put(GPIO_IC, ALL);
    uint32_t idle = get(GPIO_RIS);
    put(GPIO_IEV, pins);
    uint32_t raw = get(GPIO_RIS), masked = get(GPIO_MIS);
    put(GPIO_IE, 0x3c);
    uint32_t enabled = get(GPIO_MIS);
    put(GPIO_IC, ALL);
    uint32_t held = get(GPIO_RIS);
    put(GPIO_IE, 0);
    put(GPIO_IEV, ~pins & ALL);
    put(GPIO_IC, ALL);
    uint32_t released = get(GPIO_RIS);
    if (idle || raw != ALL || released)
        MACHINE_REPORT(failures, "GPIORIS reads %02" PRIx32 " with inactive, %02" PRIx32 " with"
                       " active and %02" PRIx32 " with inactive levels, expected 00 ff 00", idle,
                       raw, released);
    if (masked || enabled != (raw & 0x3c))
        MACHINE_REPORT(failures, "GPIOMIS reads %02" PRIx32 " with GPIOIE 00 and %02" PRIx32
                       " with 3c", masked, enabled);
    if (held != raw)
        MACHINE_REPORT(failures, "GPIOIC clears an active level, GPIORIS reads %02" PRIx32, held);
}

static test_result_t gpio_registers(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    uint32_t saved[REGISTERS];
    int count = machine_primecell_find(GPIO_PART, "ARMH0061", 0, &gpio, 1, error, sizeof(error));
    if (count < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the VM has no PL061 GPIO controller");
    printf(RIG_TAG "-note PL061 at 0x%" PRIx64 " with peripheral ID 0x%08" PRIx32 "\n",
           gpio.address, gpio.id);
    for (size_t i = 0; i < REGISTERS; ++i)
        saved[i] = get(registers[i].offset);
    check_registers();
    check_data();
    check_levels();
    for (size_t i = 0; i < REGISTERS; ++i)
        put(registers[i].offset, saved[i]);
    machine_primecell_release(&gpio, 1);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PL0003, gpio_registers,
                      "The PL061 GPIO keeps its registers and detects levels",
                      MACHINE_PL061, "3.3");
