/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0022: Capability lists are well formed.
 *
 * PCIe Base 6.4 section 7.5.1.1.11: the Capabilities Pointer names a
 * structure at or above 40h and software masks its two reserved bits. The
 * list continues through each Next Capability Pointer until 00h. Every
 * structure must lie inside the first 256 bytes and must not overlap
 * another one. Sizes follow the Power Management, MSI, PCI Express, MSI-X
 * and vendor specific definitions of sections 7.5.2, 7.7.1, 7.5.3, 7.7.2
 * and 7.9.4.
 */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/pci.h"

#define CAP_ID_PM 0x01
#define CAP_ID_PCIE 0x10
#define MAX_CAPABILITIES 48

struct span {
    unsigned start;
    unsigned end;
    uint8_t id;
};

/* Return the structure size in bytes, or 0 when the header cannot be read. */
static unsigned structure_size(int fd, unsigned position, uint8_t id, char *error,
                               size_t error_size)
{
    uint16_t control;
    uint8_t length;
    switch (id) {
    case CAP_ID_PM:
        return 8;
    case PCI_CAP_ID_MSI:
        if (pci_cfg_read_checked(fd, position + 2, &control, sizeof(control),
                                 error, error_size) < 0)
            return 0;
        return 10 + (control & MSI_CTRL_64BIT ? 4 : 0) + (control & MSI_CTRL_PVM ? 10 : 0);
    case CAP_ID_PCIE:
        if (pci_cfg_read_checked(fd, position + 2, &control, sizeof(control),
                                 error, error_size) < 0)
            return 0;
        return (control & 0xf) >= 2 ? 0x3c : 0x24;
    case PCI_CAP_ID_MSIX:
        return 12;
    case PCI_CAP_ID_VNDR:
        if (pci_cfg_read_checked(fd, position + 2, &length, sizeof(length),
                                 error, error_size) < 0)
            return 0;
        return length;
    default:
        return 2;
    }
}

static int check_function(const struct machine_function *function, char *error, size_t error_size)
{
    const char *name = machine_pci_name(function);
    int fd = pci_cfg_open(function->path);
    if (fd < 0) {
        snprintf(error, error_size, "cannot open %s configuration space", name);
        return -1;
    }
    struct pci_cap_iterator iterator = {0};
    struct span spans[MAX_CAPABILITIES];
    size_t used = 0;
    unsigned failures = 0;
    int status = 0;
    uint8_t id;
    int position;
    char walk[128];
    while ((position = pci_cap_next(fd, &iterator, &id, walk, sizeof(walk))) > 0) {
        unsigned size = structure_size(fd, (unsigned)position, id, error, error_size);
        if (!size) {
            status = -1;
            break;
        }
        if (id == PCI_CAP_ID_VNDR && size < 3)
            MACHINE_REPORT(failures, "%s vendor capability at 0x%02x has length %u",
                           name, position, size);
        if ((unsigned)position + size > 0x100)
            MACHINE_REPORT(failures, "%s capability 0x%02x at 0x%02x needs %u bytes past 100h",
                           name, id, position, (unsigned)position + size - 0x100);
        for (size_t i = 0; i < used; ++i)
            if (spans[i].start < (unsigned)position + size && (unsigned)position < spans[i].end)
                MACHINE_REPORT(failures, "%s capability 0x%02x at 0x%02x overlaps 0x%02x at 0x%02x",
                               name, id, position, spans[i].id, spans[i].start);
        if (used == MAX_CAPABILITIES) {
            MACHINE_REPORT(failures, "%s lists more than %d capabilities", name, MAX_CAPABILITIES);
            break;
        }
        spans[used++] = (struct span){(unsigned)position, (unsigned)position + size, id};
    }
    if (position < 0 && status == 0) {
        if (strstr(walk, "capability pointer"))
            MACHINE_REPORT(failures, "%s capability list: %s", name, walk);
        else {
            snprintf(error, error_size, "%s capability list: %s", name, walk);
            status = -1;
        }
    }
    close(fd);
    return status < 0 ? -1 : (int)failures;
}

static test_result_t capability_list(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    size_t count;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status >= 0 && i < count; ++i)
        if ((status = check_function(&functions[i], error, sizeof(error))) > 0)
            failures += (unsigned)status;
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0022, capability_list,
                      "Capability lists end, stay below 100h and never overlap",
                      MACHINE_PCIE_6_4, "7.5.1.1.11");
