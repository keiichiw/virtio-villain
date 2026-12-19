/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0030: Bridge header registers have the defined attributes.
 *
 * PCIe Base 6.4 section 7.5.1.3 defines the Type 1 header of Root Ports and
 * Switch Ports. The Primary, Secondary and Subordinate Bus Numbers are read
 * write and the Secondary Latency Timer is hardwired to 00h. The I/O window
 * is either read only zero or has writable bits 15:12 with an identical
 * read only capability in bits 3:0. The memory window decodes in 1 MiB
 * units with bits 3:0 read only zero. A prefetchable window that is
 * implemented reports 32 or 64 bit support in identical read only bits 3:0,
 * and its upper registers are read write only with 64 bit support. The
 * Secondary Status bits 4:0 and 6 are RsvdZ and bits 5, 7, 10 and 9 are
 * hardwired to 0. Bridge Control bits 0 to 2 are read write, bits 5 and 7
 * to 11 are hardwired to 0 and bits 15:12 are reserved. Secondary Bus Reset
 * is left to PCIE0033. Every register is restored after its check.
 */
#include <inttypes.h>
#include "machine/guest.h"
#include "machine/port.h"

struct bridge {
    const char *name;
    int fd;
    unsigned failures;
    char *error;
    size_t error_size;
};

/* Write value, read it back into readback and restore the original. */
static int probe(struct bridge *bridge, unsigned offset, size_t size, uint32_t value,
                 uint32_t *readback)
{
    uint32_t original;
    if (machine_cfg_read(bridge->fd, offset, size, &original, bridge->error,
                         bridge->error_size) < 0 ||
        machine_cfg_write(bridge->fd, offset, size, value, bridge->error,
                          bridge->error_size) < 0 ||
        machine_cfg_read(bridge->fd, offset, size, readback, bridge->error,
                         bridge->error_size) < 0)
        return -1;
    return machine_cfg_write(bridge->fd, offset, size, original, bridge->error,
                             bridge->error_size);
}

static int expect(struct bridge *bridge, const char *field, unsigned offset, size_t size,
                  uint32_t value, uint32_t mask, uint32_t expected)
{
    uint32_t readback;
    if (probe(bridge, offset, size, value, &readback) < 0)
        return -1;
    if ((readback & mask) != expected)
        MACHINE_REPORT(bridge->failures, "%s %s reads 0x%0*" PRIx32 " after writing 0x%0*" PRIx32
                       ", expected 0x%0*" PRIx32 " under mask 0x%0*" PRIx32, bridge->name,
                       field, (int)size * 2, readback, (int)size * 2, value, (int)size * 2,
                       expected, (int)size * 2, mask);
    return 0;
}

static int check_buses(struct bridge *bridge)
{
    static const struct {
        const char *field;
        unsigned offset;
    } buses[] = {{"Primary Bus Number", PCI_PRIMARY_BUS},
                 {"Secondary Bus Number", PCI_SECONDARY_BUS},
                 {"Subordinate Bus Number", PCI_SUBORDINATE_BUS}};
    for (size_t i = 0; i < sizeof(buses) / sizeof(buses[0]); ++i)
        for (uint32_t value = 0x5a; value <= 0xa5; value += 0x4b)
            if (expect(bridge, buses[i].field, buses[i].offset, 1, value, 0xff, value) < 0)
                return -1;
    return expect(bridge, "Secondary Latency Timer", PCI_SEC_LATENCY_TIMER, 1, 0xff, 0xff, 0);
}

static int check_io(struct bridge *bridge)
{
    uint32_t base, limit, base_ones, limit_ones;
    if (machine_cfg_read(bridge->fd, PCI_IO_BASE, 1, &base, bridge->error,
                         bridge->error_size) < 0 ||
        machine_cfg_read(bridge->fd, PCI_IO_LIMIT, 1, &limit, bridge->error,
                         bridge->error_size) < 0 ||
        probe(bridge, PCI_IO_BASE, 1, 0xff, &base_ones) < 0 ||
        probe(bridge, PCI_IO_LIMIT, 1, 0xff, &limit_ones) < 0)
        return -1;
    unsigned capability = base & 0xf;
    if (!(base_ones & 0xf0) && !(limit_ones & 0xf0)) {
        if (base || limit || base_ones || limit_ones)
            MACHINE_REPORT(bridge->failures, "%s I/O window without writable bits reads Base"
                           " 0x%02" PRIx32 " and Limit 0x%02" PRIx32 " instead of zero",
                           bridge->name, base_ones, limit_ones);
        capability = 0;
    } else {
        if ((base_ones & 0xf0) != 0xf0 || (limit_ones & 0xf0) != 0xf0)
            MACHINE_REPORT(bridge->failures, "%s I/O Base 0x%02" PRIx32 " and Limit 0x%02"
                           PRIx32 " do not keep bits 7:4 of a write of FFh", bridge->name,
                           base_ones, limit_ones);
        if ((base & 0xf) != (limit & 0xf) || capability > 1 || (base_ones & 0xf) != capability ||
            (limit_ones & 0xf) != capability)
            MACHINE_REPORT(bridge->failures, "%s I/O addressing capability reads 0x%" PRIx32
                           " in I/O Base and 0x%" PRIx32 " in I/O Limit, expected one read only"
                           " value of 0 or 1", bridge->name, base & 0xf, limit & 0xf);
    }
    uint32_t expected = capability == 1 ? 0xffff : 0;
    if (expect(bridge, "I/O Base Upper 16 Bits", PCI_IO_BASE_UPPER16, 2, 0xffff, 0xffff,
               expected) < 0)
        return -1;
    return expect(bridge, "I/O Limit Upper 16 Bits", PCI_IO_LIMIT_UPPER16, 2, 0xffff, 0xffff,
                  expected);
}

static int check_memory(struct bridge *bridge)
{
    if (expect(bridge, "Memory Base", PCI_MEMORY_BASE, 2, 0xffff, 0xffff, 0xfff0) < 0 ||
        expect(bridge, "Memory Limit", PCI_MEMORY_LIMIT, 2, 0xffff, 0xffff, 0xfff0) < 0 ||
        expect(bridge, "Memory Base", PCI_MEMORY_BASE, 2, 0, 0xffff, 0) < 0)
        return -1;
    uint32_t base, limit, base_ones, limit_ones;
    if (machine_cfg_read(bridge->fd, PCI_PREF_MEMORY_BASE, 2, &base, bridge->error,
                         bridge->error_size) < 0 ||
        machine_cfg_read(bridge->fd, PCI_PREF_MEMORY_LIMIT, 2, &limit, bridge->error,
                         bridge->error_size) < 0 ||
        probe(bridge, PCI_PREF_MEMORY_BASE, 2, 0xffff, &base_ones) < 0 ||
        probe(bridge, PCI_PREF_MEMORY_LIMIT, 2, 0xffff, &limit_ones) < 0)
        return -1;
    unsigned capability = 0;
    if (!(base_ones & 0xfff0) && !(limit_ones & 0xfff0)) {
        if (base || limit || base_ones || limit_ones)
            MACHINE_REPORT(bridge->failures, "%s prefetchable window without writable bits"
                           " reads Base 0x%04" PRIx32 " and Limit 0x%04" PRIx32 " instead of"
                           " zero", bridge->name, base_ones, limit_ones);
    } else {
        capability = base & 0xf;
        if ((base_ones & 0xfff0) != 0xfff0 || (limit_ones & 0xfff0) != 0xfff0)
            MACHINE_REPORT(bridge->failures, "%s Prefetchable Base 0x%04" PRIx32 " and Limit"
                           " 0x%04" PRIx32 " do not keep bits 15:4 of a write of FFFFh",
                           bridge->name, base_ones, limit_ones);
        if ((base & 0xf) != (limit & 0xf) || capability > 1 || (base_ones & 0xf) != capability ||
            (limit_ones & 0xf) != capability)
            MACHINE_REPORT(bridge->failures, "%s prefetchable addressing capability reads 0x%"
                           PRIx32 " in Base and 0x%" PRIx32 " in Limit, expected one read only"
                           " value of 0 or 1", bridge->name, base & 0xf, limit & 0xf);
    }
    uint32_t expected = capability == 1 ? UINT32_MAX : 0;
    if (expect(bridge, "Prefetchable Base Upper 32 Bits", PCI_PREF_BASE_UPPER32, 4, UINT32_MAX,
               UINT32_MAX, expected) < 0)
        return -1;
    return expect(bridge, "Prefetchable Limit Upper 32 Bits", PCI_PREF_LIMIT_UPPER32, 4,
                  UINT32_MAX, UINT32_MAX, expected);
}

static int check_control(struct bridge *bridge)
{
    uint32_t status, control;
    if (machine_cfg_read(bridge->fd, PCI_SEC_STATUS, 2, &status, bridge->error,
                         bridge->error_size) < 0 ||
        machine_cfg_read(bridge->fd, PCI_BRIDGE_CONTROL, 2, &control, bridge->error,
                         bridge->error_size) < 0)
        return -1;
    if (status & PCI_SEC_STATUS_ZERO)
        MACHINE_REPORT(bridge->failures, "%s Secondary Status 0x%04" PRIx32 " sets RsvdZ or"
                       " hardwired zero bits 0x%04" PRIx32, bridge->name, status,
                       status & PCI_SEC_STATUS_ZERO);
    if (expect(bridge, "Secondary Status", PCI_SEC_STATUS, 2, PCI_SEC_STATUS_ZERO,
               PCI_SEC_STATUS_ZERO, 0) < 0)
        return -1;
    uint32_t keep = control & ~(uint32_t)PCI_BRIDGE_CTL_BUS_RESET;
    if (expect(bridge, "Bridge Control", PCI_BRIDGE_CONTROL, 2, keep | PCI_BRIDGE_CTL_ZERO,
               PCI_BRIDGE_CTL_ZERO, 0) < 0)
        return -1;
    return expect(bridge, "Bridge Control", PCI_BRIDGE_CONTROL, 2, keep | PCI_BRIDGE_CTL_RW,
                  PCI_BRIDGE_CTL_RW, PCI_BRIDGE_CTL_RW);
}

static test_result_t bridge_header(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_port *ports;
    size_t count;
    if (machine_ports(&ports, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        struct bridge bridge = {
            .name = machine_pci_name(&ports[i].function), .fd = ports[i].fd,
            .error = error, .error_size = sizeof(error),
        };
        status = check_buses(&bridge);
        if (status == 0)
            status = check_io(&bridge);
        if (status == 0)
            status = check_memory(&bridge);
        if (status == 0)
            status = check_control(&bridge);
        failures += bridge.failures;
    }
    machine_ports_release(ports, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("no PCI Express function has a Type 1 header");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0030, bridge_header,
                      "Bridge header registers of PCI Express ports have the defined attributes",
                      MACHINE_PCIE_6_4, "7.5.1.3");
