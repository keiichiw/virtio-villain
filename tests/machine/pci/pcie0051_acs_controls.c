/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0051: ACS controls follow the capabilities they belong to.
 *
 * PCIe Base 6.4 section 7.7.11.2 requires Source Validation and Translation
 * Blocking in every Root Port and Switch Downstream Port with an ACS
 * Capability and hardwires them to 0b elsewhere. Switch Downstream Ports
 * also need P2P Request Redirect, Upstream Forwarding and Direct Translated
 * P2P. Single Functions on an Upstream Port cannot support P2P Request
 * Redirect, P2P Egress Control or Direct Translated P2P, which are tied to
 * peer Functions of a Multi-Function Device, and P2P Completion Redirect is
 * present exactly with P2P Request Redirect. Section 7.7.11.3 makes each
 * ACS Control bit read write with a default of 0b when its capability is
 * implemented and hardwires it to 0b otherwise. The enhanced controls in
 * bits 12:7 are RsvdP without ACS Enhanced Capability, as are bits 15:13.
 * The CST checks the same rules in TD_1_42.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"

#define EXT_ACS 0x000d
#define ACS_CAP 0x04
#define ACS_CTRL 0x06
#define ACS_SV 0x0001
#define ACS_TB 0x0002
#define ACS_RR 0x0004
#define ACS_CR 0x0008
#define ACS_UF 0x0010
#define ACS_EC 0x0020
#define ACS_DT 0x0040
#define ACS_BASIC 0x007f
#define ACS_ENHANCED 0x0080
#define ACS_ENHANCED_CONTROLS 0x1f80
#define ACS_RESERVED 0xe000

static int find_acs(int fd, unsigned *offset, char *error, size_t error_size)
{
    struct stat status;
    if (fstat(fd, &status) < 0 || status.st_size <= 0x100)
        return 0;
    unsigned position = 0x100;
    for (unsigned guard = 0; position >= 0x100 && position < 0x1000 && guard < 512; ++guard) {
        uint32_t header;
        if (machine_cfg_read(fd, position, 4, &header, error, error_size) < 0)
            return -1;
        if (!header || header == UINT32_MAX)
            return 0;
        if ((header & 0xffff) == EXT_ACS) {
            *offset = position;
            return 1;
        }
        position = header >> 20;
    }
    return 0;
}

static unsigned check_acs(const struct machine_express *function, unsigned offset,
                          int multifunction, char *error, size_t error_size, int *status)
{
    const char *name = machine_pci_name(&function->function);
    unsigned failures = 0, type = function->express ? machine_express_type(function) : ~0u;
    int fd = function->fd;
    uint32_t capability, control, set, clear;
    if (machine_cfg_read(fd, offset + ACS_CAP, 2, &capability, error, error_size) < 0 ||
        machine_cfg_read(fd, offset + ACS_CTRL, 2, &control, error, error_size) < 0) {
        *status = -1;
        return 0;
    }
    int root = type == PCI_EXP_TYPE_ROOT_PORT, switch_port = type == PCI_EXP_TYPE_DOWNSTREAM;
    uint32_t required = 0, forbidden = 0;
    if (root || switch_port)
        required |= ACS_SV | ACS_TB;
    else
        forbidden |= ACS_SV | ACS_TB | ACS_UF;
    if (switch_port)
        required |= ACS_RR | ACS_UF | ACS_DT;
    if (!root && !switch_port && !multifunction)
        forbidden |= ACS_RR | ACS_EC | ACS_DT;
    if ((capability & required) != required)
        MACHINE_REPORT(failures, "%s ACS Capability 0x%04" PRIx32 " lacks required bits 0x%04"
                       PRIx32, name, capability, required & ~capability);
    if (capability & forbidden)
        MACHINE_REPORT(failures, "%s ACS Capability 0x%04" PRIx32 " sets bits 0x%04" PRIx32
                       " that its Function type hardwires to 0b", name, capability,
                       capability & forbidden);
    if (!!(capability & ACS_RR) != !!(capability & ACS_CR))
        MACHINE_REPORT(failures, "%s ACS P2P Completion Redirect does not follow P2P Request"
                       " Redirect, ACS Capability 0x%04" PRIx32, name, capability);
    if (control & (ACS_BASIC | ACS_ENHANCED_CONTROLS))
        MACHINE_REPORT(failures, "%s ACS Control 0x%04" PRIx32 " sets enables that default to"
                       " 0b", name, control);
    uint32_t probe = ACS_BASIC | ACS_RESERVED |
                     (capability & ACS_ENHANCED ? 0 : ACS_ENHANCED_CONTROLS);
    if (machine_cfg_try(fd, offset + ACS_CTRL, 2, probe, probe, &set, error, error_size) < 0 ||
        machine_cfg_try(fd, offset + ACS_CTRL, 2, ACS_BASIC, 0, &clear, error,
                        error_size) < 0) {
        *status = -1;
        return failures;
    }
    uint32_t implemented = capability & ACS_BASIC;
    if ((set & ACS_BASIC) != implemented || (clear & ACS_BASIC))
        MACHINE_REPORT(failures, "%s ACS Control reads 0x%04" PRIx32 " after writing ones and"
                       " 0x%04" PRIx32 " after writing zeros, expected 0x%04" PRIx32
                       " and 0", name, set & ACS_BASIC, clear & ACS_BASIC, implemented);
    if ((set ^ control) & probe & ~ACS_BASIC)
        MACHINE_REPORT(failures, "%s ACS Control keeps RsvdP bits 0x%04" PRIx32 " written as"
                       " ones", name, set & probe & ~ACS_BASIC);
    return failures;
}

static test_result_t acs_controls(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count, checked = 0;
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        unsigned offset = 0;
        int found = find_acs(functions[i].fd, &offset, error, sizeof(error));
        if (found < 0) {
            status = -1;
            break;
        }
        if (!found)
            continue;
        int multifunction = 0;
        for (size_t j = 0; j < count; ++j)
            if (j != i && functions[j].function.domain == functions[i].function.domain &&
                functions[j].function.bus == functions[i].function.bus &&
                functions[j].function.device == functions[i].function.device)
                multifunction = 1;
        ++checked;
        failures += check_acs(&functions[i], offset, multifunction, error, sizeof(error),
                              &status);
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function has an ACS Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0051, acs_controls, "ACS controls follow the capabilities they belong to",
                      MACHINE_PCIE_6_4, "7.7.11");
