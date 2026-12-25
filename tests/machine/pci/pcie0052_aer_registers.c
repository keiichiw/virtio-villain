/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0052: AER registers follow their sticky and reserved attributes.
 *
 * PCIe Base 6.4 section 7.8.4 implements each optional error bit as a group
 * across the Status, Mask and Severity registers and hardwires the bits of
 * errors that are not implemented to 0b. Status bits are RW1CS and start at
 * 0b, Mask bits are RWS and start at 0b except the masks that sections 7.8.4.3
 * and 7.8.4.6 Set by default. Those are the Uncorrectable Internal and
 * Poisoned TLP Egress Blocked masks and the Correctable masks for Advisory
 * Non-Fatal, Corrected Internal and Header Log Overflow errors. Section
 * 7.8.4.4 lists the default Severity of each Uncorrectable Error. Section
 * 7.8.4.7 hardwires the ECRC Generation, ECRC Check and Multiple Header
 * Recording enables to 0b without their capabilities. Root Ports and Root
 * Complex Event Collectors add the Root Error Command register of section
 * 7.8.4.9 with three read write enables that start at 0b, and the Root Error
 * Status register of section 7.8.4.10 with RW1CS error bits and RsvdZ bits
 * 26:7. The test reads the defaults first, then writes the registers and
 * restores them.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"

#define EXT_AER 0x0001
#define UNCORRECTABLE_STATUS 0x04
#define UNCORRECTABLE_MASK 0x08
#define UNCORRECTABLE_SEVERITY 0x0c
#define CORRECTABLE_STATUS 0x10
#define CORRECTABLE_MASK 0x14
#define CAPABILITIES_CONTROL 0x18
#define ROOT_COMMAND 0x2c
#define ROOT_STATUS 0x30
/* Bit 0 of the Uncorrectable registers is undefined and ignored everywhere. */
#define UNDEFINED 0x00000001u
#define UNCORRECTABLE_DEFINED 0xfffff030u
#define UNCORRECTABLE_MASK_DEFAULT 0x04400000u
#define SEVERITY_DEFAULT 0x10462030u
#define CORRECTABLE_DEFINED 0x0000f1c1u
#define CORRECTABLE_MASK_DEFAULT 0x0000e000u
#define ECRC_GENERATION_CAPABLE 0x0020
#define ECRC_GENERATION_ENABLE 0x0040
#define ECRC_CHECK_CAPABLE 0x0080
#define ECRC_CHECK_ENABLE 0x0100
#define HEADERS_CAPABLE 0x0200
#define HEADERS_ENABLE 0x0400
#define ROOT_ENABLES 0x00000007u
#define ROOT_ERRORS 0x0000007fu
#define ROOT_RSVDZ 0x07ffff80u

struct aer {
    const char *name;
    int fd;
    unsigned base;
};

static int find_aer(int fd, unsigned *offset, char *error, size_t error_size)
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
        if ((header & 0xffff) == EXT_AER) {
            *offset = position;
            return 1;
        }
        position = header >> 20;
    }
    return 0;
}

static int read32(const struct aer *aer, unsigned offset, uint32_t *value, char *error,
                  size_t error_size)
{
    return machine_cfg_read(aer->fd, aer->base + offset, 4, value, error, error_size);
}

/* Return the bits of mask that keep a written 1 and a written 0. */
static int writable(const struct aer *aer, unsigned offset, uint32_t mask, uint32_t *bits,
                    char *error, size_t error_size)
{
    uint32_t set, clear;
    if (machine_cfg_try(aer->fd, aer->base + offset, 4, mask, mask, &set, error,
                        error_size) < 0 ||
        machine_cfg_try(aer->fd, aer->base + offset, 4, mask, 0, &clear, error, error_size) < 0)
        return -1;
    *bits = set & ~clear & mask;
    return 0;
}

static unsigned check_errors(const struct aer *aer, unsigned status_offset, unsigned mask_offset,
                             uint32_t defined, uint32_t undefined, uint32_t mask_default,
                             const char *kind, uint32_t *implemented, char *error,
                             size_t error_size, int *status)
{
    unsigned failures = 0;
    uint32_t value, mask, after;
    if (read32(aer, status_offset, &value, error, error_size) < 0 ||
        read32(aer, mask_offset, &mask, error, error_size) < 0 ||
        writable(aer, mask_offset, ~undefined, implemented, error, error_size) < 0 ||
        machine_cfg_write(aer->fd, aer->base + status_offset, 4, 0, error, error_size) < 0 ||
        read32(aer, status_offset, &after, error, error_size) < 0) {
        *status = -1;
        return 0;
    }
    value &= ~undefined;
    mask &= ~undefined;
    after &= ~undefined;
    if (*implemented & ~defined)
        MACHINE_REPORT(failures, "%s %s Error Mask keeps reserved bits 0x%08" PRIx32, aer->name,
                       kind, *implemented & ~defined);
    if (value & defined)
        MACHINE_REPORT(failures, "%s %s Error Status 0x%08" PRIx32 " reports errors that"
                       " nothing caused", aer->name, kind, value);
    if (value & ~defined)
        MACHINE_REPORT(failures, "%s %s Error Status 0x%08" PRIx32 " sets reserved bits",
                       aer->name, kind, value);
    if (after != value)
        MACHINE_REPORT(failures, "%s %s Error Status changes from 0x%08" PRIx32 " to 0x%08"
                       PRIx32 " on a write of zeros", aer->name, kind, value, after);
    if (mask != (mask_default & *implemented))
        MACHINE_REPORT(failures, "%s %s Error Mask starts at 0x%08" PRIx32 ", expected 0x%08"
                       PRIx32 " for implemented errors 0x%08" PRIx32, aer->name, kind, mask,
                       mask_default & *implemented, *implemented);
    return failures;
}

static unsigned check_aer(const struct aer *aer, unsigned type, char *error, size_t error_size,
                          int *status)
{
    unsigned failures = 0;
    uint32_t uncorrectable, correctable, severity, severity_bits, control, readback;
    failures += check_errors(aer, UNCORRECTABLE_STATUS, UNCORRECTABLE_MASK,
                             UNCORRECTABLE_DEFINED, UNDEFINED, UNCORRECTABLE_MASK_DEFAULT,
                             "Uncorrectable", &uncorrectable, error, error_size, status);
    if (*status == 0)
        failures += check_errors(aer, CORRECTABLE_STATUS, CORRECTABLE_MASK, CORRECTABLE_DEFINED,
                                 0, CORRECTABLE_MASK_DEFAULT, "Correctable", &correctable,
                                 error, error_size, status);
    if (*status < 0 ||
        read32(aer, UNCORRECTABLE_SEVERITY, &severity, error, error_size) < 0 ||
        writable(aer, UNCORRECTABLE_SEVERITY, ~UNDEFINED, &severity_bits, error,
                 error_size) < 0 ||
        machine_cfg_read(aer->fd, aer->base + CAPABILITIES_CONTROL, 4, &control, error,
                         error_size) < 0)
        goto fail;
    if (severity_bits != uncorrectable)
        MACHINE_REPORT(failures, "%s implements Severity bits 0x%08" PRIx32 " but Mask bits 0x%08"
                       PRIx32 ", which must form the same group", aer->name, severity_bits,
                       uncorrectable);
    if ((severity & ~UNDEFINED) != (SEVERITY_DEFAULT & uncorrectable))
        MACHINE_REPORT(failures, "%s Uncorrectable Error Severity starts at 0x%08" PRIx32
                       ", expected 0x%08" PRIx32, aer->name, severity,
                       SEVERITY_DEFAULT & uncorrectable);
    static const struct {
        uint32_t capable, enable;
        const char *name;
    } enables[] = {
        {ECRC_GENERATION_CAPABLE, ECRC_GENERATION_ENABLE, "ECRC Generation Enable"},
        {ECRC_CHECK_CAPABLE, ECRC_CHECK_ENABLE, "ECRC Check Enable"},
        {HEADERS_CAPABLE, HEADERS_ENABLE, "Multiple Header Recording Enable"},
    };
    for (size_t i = 0; i < sizeof(enables) / sizeof(enables[0]); ++i) {
        if (control & enables[i].capable)
            continue;
        if (machine_cfg_try(aer->fd, aer->base + CAPABILITIES_CONTROL, 4, enables[i].enable,
                            enables[i].enable, &readback, error, error_size) < 0)
            goto fail;
        if (readback & enables[i].enable)
            MACHINE_REPORT(failures, "%s keeps %s without its capability", aer->name,
                           enables[i].name);
    }
    if (type != PCI_EXP_TYPE_ROOT_PORT && type != PCI_EXP_TYPE_RC_EVENT_COLLECTOR)
        return failures;
    uint32_t command, root, root_bits, after;
    if (read32(aer, ROOT_COMMAND, &command, error, error_size) < 0 ||
        read32(aer, ROOT_STATUS, &root, error, error_size) < 0 ||
        writable(aer, ROOT_COMMAND, UINT32_MAX, &root_bits, error, error_size) < 0 ||
        machine_cfg_write(aer->fd, aer->base + ROOT_STATUS, 4, ~ROOT_ERRORS, error,
                          error_size) < 0 ||
        read32(aer, ROOT_STATUS, &after, error, error_size) < 0)
        goto fail;
    if (command)
        MACHINE_REPORT(failures, "%s Root Error Command 0x%08" PRIx32 " sets bits that start at"
                       " 0b", aer->name, command);
    if (root_bits != ROOT_ENABLES)
        MACHINE_REPORT(failures, "%s Root Error Command keeps bits 0x%08" PRIx32 ", expected"
                       " the three reporting enables 0x%08" PRIx32, aer->name, root_bits,
                       ROOT_ENABLES);
    if (root & (ROOT_ERRORS | ROOT_RSVDZ))
        MACHINE_REPORT(failures, "%s Root Error Status 0x%08" PRIx32 " reports errors or sets"
                       " RsvdZ bits", aer->name, root);
    if (after != root)
        MACHINE_REPORT(failures, "%s Root Error Status changes from 0x%08" PRIx32 " to 0x%08"
                       PRIx32 " on a write to read only and RsvdZ bits", aer->name, root, after);
    return failures;
fail:
    *status = -1;
    return failures;
}

static test_result_t aer_registers(void *context)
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
        struct aer aer = {.name = machine_pci_name(&functions[i].function),
                          .fd = functions[i].fd};
        int found = find_aer(aer.fd, &aer.base, error, sizeof(error));
        if (found < 0) {
            status = -1;
            break;
        }
        if (!found)
            continue;
        ++checked;
        failures += check_aer(&aer, functions[i].express ? machine_express_type(&functions[i]) :
                                    ~0u, error, sizeof(error), &status);
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function has an AER Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0052, aer_registers,
                      "AER registers follow their sticky and reserved attributes",
                      MACHINE_PCIE_6_4, "7.8.4");
