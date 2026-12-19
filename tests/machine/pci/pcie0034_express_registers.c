/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0034: PCI Express Capabilities and Link registers are consistent.
 *
 * PCIe Base 6.4 section 7.5.3.2 hardwires the Capability Version to 2h and
 * allows Device/Port Types 0h, 1h, 9h and Ah with a Type 0 header and 4h to
 * 8h with a Type 1 header. Section 7.5.3.6 encodes Max Link Speed as the
 * highest set bit of the Supported Link Speeds Vector in section 7.5.3.18
 * and allows Maximum Link Widths of x1, x2, x4, x8 and x16. A vector of
 * zero keeps the encoding of earlier hardware, where 0001b and 0010b stand
 * for 2.5 and 5.0 GT/s, as the implementation note of section 7.5.3.18
 * describes. A Downstream Port that is hot-plug capable or supports more
 * than 5.0 GT/s must report Data Link Layer Link Active, which section
 * 7.5.3.8 sets while the Link is up. It must therefore match a device on
 * the secondary bus, and while the Link is up the Current Link Speed and
 * Negotiated Link Width of the port must be supported values within its
 * maximum.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

struct express {
    const char *name;
    int fd;
    uint8_t offset;
    uint32_t flags, link_capabilities, link_status, slot_capabilities, speeds;
};

static int same(const struct machine_function *a, const struct machine_function *b)
{
    return a->domain == b->domain && a->bus == b->bus && a->device == b->device &&
           a->function == b->function;
}

static int valid_width(unsigned width)
{
    return width == 1 || width == 2 || width == 4 || width == 8 || width == 16;
}

static int read_express(struct express *express, char *error, size_t error_size)
{
    int fd = express->fd;
    unsigned base = express->offset;
    return machine_cfg_read(fd, base + PCI_EXP_FLAGS, 2, &express->flags, error, error_size) ||
           machine_cfg_read(fd, base + PCI_EXP_LNKCAP, 4, &express->link_capabilities, error,
                            error_size) ||
           machine_cfg_read(fd, base + PCI_EXP_LNKSTA, 2, &express->link_status, error,
                            error_size) ||
           machine_cfg_read(fd, base + PCI_EXP_SLTCAP, 4, &express->slot_capabilities, error,
                            error_size) ||
           machine_cfg_read(fd, base + PCI_EXP_LNKCAP2, 4, &express->speeds, error,
                            error_size) ? -1 : 0;
}

static unsigned check_common(const struct express *express, const struct machine_function *function)
{
    unsigned failures = 0, type = (express->flags & PCI_EXP_FLAGS_TYPE) >> 4;
    unsigned layout = function->header_type & PCI_HEADER_LAYOUT;
    if ((express->flags & PCI_EXP_FLAGS_VERSION) != 2)
        MACHINE_REPORT(failures, "%s Capability Version is %" PRIu32 ", expected 2",
                       express->name, express->flags & PCI_EXP_FLAGS_VERSION);
    int type0 = type == PCI_EXP_TYPE_ENDPOINT || type == PCI_EXP_TYPE_LEGACY_ENDPOINT ||
                type == PCI_EXP_TYPE_RC_ENDPOINT || type == PCI_EXP_TYPE_RC_EVENT_COLLECTOR;
    int type1 = type >= PCI_EXP_TYPE_ROOT_PORT && type <= PCI_EXP_TYPE_PCI_BRIDGE;
    if ((layout == 0 && !type0) || (layout == 1 && !type1))
        MACHINE_REPORT(failures, "%s Device/Port Type %xh does not belong to a Type %u header",
                       express->name, type, layout);
    if (type == PCI_EXP_TYPE_RC_ENDPOINT || type == PCI_EXP_TYPE_RC_EVENT_COLLECTOR)
        return failures;
    unsigned speed = express->link_capabilities & PCI_EXP_LNKCAP_SPEED;
    unsigned width = (express->link_capabilities & PCI_EXP_LNKCAP_WIDTH) >> 4;
    uint32_t vector = (express->speeds & PCI_EXP_LNKCAP2_SPEEDS) >> 1;
    if (!vector && speed != 1 && speed != 2)
        MACHINE_REPORT(failures, "%s Max Link Speed %u needs a Supported Link Speeds Vector,"
                       " which is 0", express->name, speed);
    else if (vector && (!speed || speed > 6 || !(vector & (1u << (speed - 1))) ||
                        vector >> speed))
        MACHINE_REPORT(failures, "%s Max Link Speed %u is not the highest bit of the Supported"
                       " Link Speeds Vector 0x%02" PRIx32, express->name, speed, vector);
    if (!valid_width(width))
        MACHINE_REPORT(failures, "%s Maximum Link Width %u is a reserved encoding",
                       express->name, width);
    return failures;
}

static unsigned check_downstream(const struct express *express, int occupied)
{
    unsigned failures = 0;
    uint32_t vector = (express->speeds & PCI_EXP_LNKCAP2_SPEEDS) >> 1;
    int reporting = !!(express->link_capabilities & PCI_EXP_LNKCAP_DLLLA);
    int fast = vector >> 2 != 0;
    int hotplug = (express->flags & PCI_EXP_FLAGS_SLOT) &&
                  (express->slot_capabilities & PCI_EXP_SLTCAP_HPC);
    if (!reporting && (fast || hotplug))
        MACHINE_REPORT(failures, "%s does not report Data Link Layer Link Active although it"
                       "%s%s", express->name, fast ? " supports more than 5.0 GT/s" : "",
                       hotplug ? (fast ? " and is hot-plug capable" : " is hot-plug capable")
                               : "");
    if (!reporting)
        return failures;
    int active = !!(express->link_status & PCI_EXP_LNKSTA_DLLLA);
    if (active != occupied)
        MACHINE_REPORT(failures, "%s Data Link Layer Link Active is %d, but the secondary bus"
                       " %s a device", express->name, active, occupied ? "has" : "has no");
    if (!active)
        return failures;
    unsigned current = express->link_status & PCI_EXP_LNKSTA_SPEED;
    unsigned width = (express->link_status & PCI_EXP_LNKSTA_WIDTH) >> 4;
    unsigned maximum = (express->link_capabilities & PCI_EXP_LNKCAP_WIDTH) >> 4;
    int supported = vector ? current && current <= 6 && (vector & (1u << (current - 1)))
                           : current == 1 || current == 2;
    if (!supported || current > (express->link_capabilities & PCI_EXP_LNKCAP_SPEED))
        MACHINE_REPORT(failures, "%s Current Link Speed %u is not a supported speed up to the"
                       " maximum", express->name, current);
    if (!valid_width(width) || width > maximum)
        MACHINE_REPORT(failures, "%s Negotiated Link Width %u exceeds the maximum %u or is"
                       " reserved", express->name, width, maximum);
    return failures;
}

static test_result_t express_registers(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    struct machine_port *ports;
    size_t count, port_count, checked = 0;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0) {
        free(functions);
        TINFRA("%s", error);
    }
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        struct express express = {.name = machine_pci_name(&functions[i])};
        express.fd = pci_cfg_open(functions[i].path);
        if (express.fd < 0) {
            snprintf(error, sizeof(error), "cannot open %s/config", functions[i].path);
            status = -1;
            break;
        }
        int found = machine_pci_capability(express.fd, PCI_CAP_ID_EXP, &express.offset, error,
                                           sizeof(error));
        if (found == 1 && read_express(&express, error, sizeof(error)) < 0)
            found = -1;
        close(express.fd);
        if (found < 0) {
            status = -1;
            break;
        }
        if (!found)
            continue;
        ++checked;
        failures += check_common(&express, &functions[i]);
        for (size_t p = 0; p < port_count; ++p)
            if (same(&ports[p].function, &functions[i]) && machine_port_downstream(&ports[p]))
                failures += check_downstream(&express,
                                             machine_port_occupied(&ports[p], functions, count));
    }
    machine_ports_release(ports, port_count);
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function has a PCI Express Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0034, express_registers,
                      "PCI Express Capabilities, Link Capabilities and Link Status agree",
                      MACHINE_PCIE_6_4, "7.5.3.2");
