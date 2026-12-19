/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0016: CONFIG_ADDRESS latches only DWORD writes.
 *
 * PCIe Base 6.4 section 7.2.1 keeps the configuration model of [PCI],
 * whose section 3.2.2.3.2 in revision 3.0 defines CONFIG_ADDRESS at CF8h
 * and CONFIG_DATA at CFCh. A full DWORD write latches CONFIG_ADDRESS and a
 * DWORD read returns it. Byte and word accesses to CF8h to CFBh have no
 * effect on CONFIG_ADDRESS. CONFIG_DATA accepts byte, word and DWORD
 * accesses to the bytes of the selected register, and only while the
 * Enable bit is set. Writes use the Interrupt Line register where it holds
 * a written value. The word write at CF8h writes 00h to CF9h, which leaves
 * a reset control register there without a reset request.
 */
#include <inttypes.h>
#include <stdlib.h>
#if defined(__x86_64__)
#include <sys/io.h>
#endif
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"

#if defined(__x86_64__)
static const struct {
    unsigned short port;
    unsigned size;
    uint16_t value;
} partial[] = {
    {0xcf8, 1, 0x54}, {0xcfa, 1, 0x0a}, {0xcfb, 1, 0x7f}, {0xcf8, 2, 0x0054}, {0xcfa, 2, 0x7f0a},
};

static unsigned check_latch(const char *name, uint32_t address)
{
    unsigned failures = 0;
    outl(address, PCI_CONF1_ADDRESS_PORT);
    uint32_t latched = inl(PCI_CONF1_ADDRESS_PORT);
    if (latched != address)
        MACHINE_REPORT(failures, "%s: CONFIG_ADDRESS reads 0x%08" PRIx32 " after a DWORD write"
                       " of 0x%08" PRIx32, name, latched, address);
    for (size_t i = 0; i < sizeof(partial) / sizeof(partial[0]); ++i) {
        outl(address, PCI_CONF1_ADDRESS_PORT);
        if (partial[i].size == 1)
            outb((uint8_t)partial[i].value, partial[i].port);
        else
            outw(partial[i].value, partial[i].port);
        latched = inl(PCI_CONF1_ADDRESS_PORT);
        if (latched != address)
            MACHINE_REPORT(failures, "%s: a %u byte write of 0x%" PRIx16 " to port %Xh changed"
                           " CONFIG_ADDRESS from 0x%08" PRIx32 " to 0x%08" PRIx32, name,
                           partial[i].size, partial[i].value, partial[i].port, address, latched);
    }
    return failures;
}

static unsigned check_data_reads(const char *name, uint32_t address, uint32_t expected)
{
    unsigned failures = 0;
    for (unsigned shift = 0; shift < 4; ++shift) {
        outl(address, PCI_CONF1_ADDRESS_PORT);
        uint8_t actual = inb(PCI_CONF1_DATA_PORT + shift);
        if (actual != (uint8_t)(expected >> (8 * shift)))
            MACHINE_REPORT(failures, "%s: a byte read of port %Xh returned 0x%02x, expected"
                           " 0x%02x", name, PCI_CONF1_DATA_PORT + shift, actual,
                           (uint8_t)(expected >> (8 * shift)));
    }
    for (unsigned shift = 0; shift < 4; shift += 2) {
        outl(address, PCI_CONF1_ADDRESS_PORT);
        uint16_t actual = inw(PCI_CONF1_DATA_PORT + shift);
        if (actual != (uint16_t)(expected >> (8 * shift)))
            MACHINE_REPORT(failures, "%s: a word read of port %Xh returned 0x%04x, expected"
                           " 0x%04x", name, PCI_CONF1_DATA_PORT + shift, actual,
                           (uint16_t)(expected >> (8 * shift)));
    }
    outl(address & ~PCI_CONF1_ENABLE, PCI_CONF1_ADDRESS_PORT);
    uint32_t disabled = inl(PCI_CONF1_DATA_PORT);
    if (disabled == expected)
        MACHINE_REPORT(failures, "%s: CONFIG_DATA returns register 0x%08" PRIx32 " with the"
                       " Enable bit clear", name, expected);
    return failures;
}

static unsigned check_data_writes(const char *name, uint32_t address, volatile uint8_t *config)
{
    unsigned failures = 0;
    uint8_t line = rig_mmio_read8(config + PCI_INTERRUPT_LINE);
    uint8_t pin = rig_mmio_read8(config + PCI_INTERRUPT_PIN);
    outl(address, PCI_CONF1_ADDRESS_PORT);
    outb(line ^ 0x5a, PCI_CONF1_DATA_PORT);
    uint8_t actual = rig_mmio_read8(config + PCI_INTERRUPT_LINE);
    if (actual != (line ^ 0x5a))
        MACHINE_REPORT(failures, "%s: Interrupt Line reads 0x%02x after a byte write of 0x%02x"
                       " to CFCh", name, actual, line ^ 0x5a);
    outl(address, PCI_CONF1_ADDRESS_PORT);
    outb(pin ^ 0xff, PCI_CONF1_DATA_PORT + 1);
    actual = rig_mmio_read8(config + PCI_INTERRUPT_LINE);
    if (actual != (line ^ 0x5a))
        MACHINE_REPORT(failures, "%s: a byte write to CFDh changed Interrupt Line from 0x%02x"
                       " to 0x%02x", name, line ^ 0x5a, actual);
    outl(address, PCI_CONF1_ADDRESS_PORT);
    outw((uint16_t)(pin << 8 | (line ^ 0xa5)), PCI_CONF1_DATA_PORT);
    actual = rig_mmio_read8(config + PCI_INTERRUPT_LINE);
    if (actual != (line ^ 0xa5))
        MACHINE_REPORT(failures, "%s: Interrupt Line reads 0x%02x after a word write of 0x%02x"
                       " to CFCh", name, actual, line ^ 0xa5);
    outl(address & ~PCI_CONF1_ENABLE, PCI_CONF1_ADDRESS_PORT);
    outb(line, PCI_CONF1_DATA_PORT);
    actual = rig_mmio_read8(config + PCI_INTERRUPT_LINE);
    if (actual != (line ^ 0xa5))
        MACHINE_REPORT(failures, "%s: a write to CFCh with the Enable bit clear changed"
                       " Interrupt Line from 0x%02x to 0x%02x", name, line ^ 0xa5, actual);
    rig_mmio_write8(config + PCI_INTERRUPT_LINE, line);
    return failures;
}

#endif

static test_result_t config_address(void *context)
{
    (void)context;
#if !defined(__x86_64__)
    TSKIP("the PCI-compatible Configuration Mechanism uses x86 I/O ports");
#else
    char error[MACHINE_ERROR_SIZE];
    int available = machine_conf1_open(error, sizeof(error));
    if (available < 0)
        TINFRA("%s", error);
    if (!available)
        TSKIP("CONFIG_ADDRESS does not return a DWORD written to it, the PCI-compatible"
              " mechanism is absent");
    struct machine_function *functions;
    size_t count;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    struct rig_phys_mapping mapping = {0};
    const struct machine_function *target = NULL;
    int writable = 0, status = 0;
    for (size_t i = 0; status == 0 && i < count && !writable; ++i) {
        if (functions[i].domain)
            continue;
        if (mapping.mapping)
            rig_phys_unmap(&mapping);
        status = machine_ecam_function(&functions[i], &mapping, error, sizeof(error));
        if (status == 0) {
            target = &functions[i];
            writable = machine_ecam_line_writable(mapping.base);
        }
    }
    if (status < 0 || !target) {
        free(functions);
        if (status < 0)
            TINFRA("%s", error);
        TSKIP("no function on segment 0");
    }
    const char *name = machine_pci_name(target);
    uint32_t id = rig_mmio_read32(mapping.base);
    unsigned failures = check_latch(name, machine_conf1_address(target->bus, target->device,
                                                                target->function, 0));
    failures += check_data_reads(name, machine_conf1_address(target->bus, target->device,
                                                             target->function, 0), id);
    if (writable)
        failures += check_data_writes(name, machine_conf1_address(target->bus, target->device,
                                                                  target->function,
                                                                  PCI_INTERRUPT_LINE),
                                      mapping.base);
    else
        printf(RIG_TAG "-note no function on segment 0 holds a written Interrupt Line\n");
    rig_phys_unmap(&mapping);
    free(functions);
    return failures ? TEST_FAIL : TEST_PASS;
#endif
}

REGISTER_MACHINE_TEST(PCIE0016, config_address,
                      "CONFIG_ADDRESS latches only DWORD writes and CONFIG_DATA honors byte lanes",
                      MACHINE_PCIE_6_4, "7.2.1");
