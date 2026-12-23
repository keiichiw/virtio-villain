/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0041: MSI-X structures lie in memory BARs and start with every vector
 * masked.
 *
 * PCIe Base 6.4 section 7.7.2 allows one MSI-X Capability per Function. The
 * Table BIR and PBA BIR of sections 7.7.2.3 and 7.7.2.4 select a memory BAR
 * at 10h to 24h. Values 6 and 7 are reserved and a Type 1 header also
 * reserves 2 to 5. For a 64 bit BAR the BIR names its lower DWORD. The
 * MSI-X Table holds Table Size plus one entries of 16 bytes and the PBA one
 * bit per entry packed into QWORDs. Both must fit their BAR and must not
 * overlap each other. Bits 13:11 of Message Control read zero and ignore
 * writes. A Function without a driver whose MSI-X is disabled still shows
 * the defaults of sections 7.7.2.5 to 7.7.2.9. Every Vector Control holds
 * only the Mask bit, Message Address bits 1:0 read zero and no Pending bit
 * is set. Message Address, Message Upper Address and Message Data are read
 * write, and section 7.7.2.2 keeps the per vector Mask bits unchanged when
 * the Function Mask changes.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define MSIX_TABLE 0x04
#define MSIX_PBA 0x08
#define MSIX_SIZE 0x07ff
#define MSIX_RESERVED 0x3800
#define ENTRY_SIZE 16
#define VECTOR_MASK 1u

struct structure {
    const char *name;
    unsigned bir;
    uint64_t offset, length, start, size;
};

static int upper_half(int fd, unsigned index, char *error, size_t error_size)
{
    for (unsigned i = 0; i < index; ++i) {
        struct machine_bar bar;
        if (machine_bar_read(fd, i, &bar, error, error_size) < 0)
            return -1;
        if (bar.is64 && i + 1 == index)
            return 1;
        i += bar.is64 ? 1 : 0;
    }
    return 0;
}

/* Return 1 when the structure lies in its BAR, 0 after a reported violation and -1 on error. */
static int check_structure(const char *name, int fd, const struct machine_function *function,
                           struct structure *structure, unsigned *failures, char *error,
                           size_t error_size)
{
    int type1 = (function->header_type & PCI_HEADER_LAYOUT) == 1;
    if (structure->bir > 5 || (type1 && structure->bir > 1)) {
        MACHINE_REPORT(*failures, "%s %s BIR %u is reserved", name, structure->name,
                       structure->bir);
        return 0;
    }
    struct machine_bar bar;
    int upper = upper_half(fd, structure->bir, error, error_size);
    if (upper < 0 || machine_bar_read(fd, structure->bir, &bar, error, error_size) < 0 ||
        machine_bar_resource(function, structure->bir, &structure->start, &structure->size,
                             error, error_size) < 0)
        return -1;
    if (upper)
        MACHINE_REPORT(*failures, "%s %s BIR %u selects the upper DWORD of a 64 bit BAR",
                       name, structure->name, structure->bir);
    else if (bar.io)
        MACHINE_REPORT(*failures, "%s %s BIR %u selects an I/O BAR", name, structure->name,
                       structure->bir);
    else if (!structure->size)
        MACHINE_REPORT(*failures, "%s %s BIR %u selects a BAR that is not implemented", name,
                       structure->name, structure->bir);
    else if (structure->offset + structure->length > structure->size)
        MACHINE_REPORT(*failures, "%s %s at 0x%" PRIx64 " with 0x%" PRIx64 " bytes exceeds"
                       " BAR %u of 0x%" PRIx64 " bytes", name, structure->name,
                       structure->offset, structure->length, structure->bir, structure->size);
    else
        return 1;
    return 0;
}

static int read32(uint64_t address, uint32_t *value, char *error, size_t error_size)
{
    return machine_phys_read32(address, value, error, error_size);
}

static unsigned check_entries(const char *name, int fd, uint8_t capability, uint32_t message,
                              uint64_t table, uint64_t pba, unsigned entries, char *error,
                              size_t error_size, int *status)
{
    unsigned failures = 0;
    uint32_t *controls = calloc(entries, sizeof(*controls));
    if (!controls) {
        snprintf(error, error_size, "cannot allocate %u vector controls", entries);
        *status = -1;
        return 0;
    }
    for (unsigned k = 0; *status == 0 && k < entries; ++k) {
        uint64_t entry = table + (uint64_t)k * ENTRY_SIZE;
        uint32_t address, control;
        if (read32(entry, &address, error, error_size) < 0 ||
            read32(entry + 12, &control, error, error_size) < 0) {
            *status = -1;
            break;
        }
        controls[k] = control;
        if (address & 3)
            MACHINE_REPORT(failures, "%s entry %u Message Address 0x%08" PRIx32 " has bits 1:0"
                           " set", name, k, address);
        if (control != VECTOR_MASK)
            MACHINE_REPORT(failures, "%s entry %u Vector Control is 0x%08" PRIx32 ", the"
                           " default is 0x00000001", name, k, control);
    }
    for (unsigned word = 0; *status == 0 && word < (entries + 63) / 64 * 2; ++word) {
        uint32_t pending;
        if (read32(pba + 4ull * word, &pending, error, error_size) < 0) {
            *status = -1;
            break;
        }
        if (pending)
            MACHINE_REPORT(failures, "%s PBA DWORD %u is 0x%08" PRIx32 " before any vector was"
                           " enabled", name, word, pending);
    }
    uint32_t masked;
    if (*status == 0 &&
        (machine_cfg_write(fd, capability + PCI_MSIX_FLAGS, 2, message | PCI_MSIX_FLAGS_MASKALL,
                           error, error_size) < 0 ||
         machine_cfg_read(fd, capability + PCI_MSIX_FLAGS, 2, &masked, error, error_size) < 0))
        *status = -1;
    if (*status == 0 && !(masked & PCI_MSIX_FLAGS_MASKALL))
        MACHINE_REPORT(failures, "%s Function Mask does not keep a written 1", name);
    for (unsigned k = 0; *status == 0 && k < entries; ++k) {
        uint32_t control;
        if (read32(table + (uint64_t)k * ENTRY_SIZE + 12, &control, error, error_size) < 0) {
            *status = -1;
            break;
        }
        if (control != controls[k])
            MACHINE_REPORT(failures, "%s entry %u Vector Control changes from 0x%08" PRIx32
                           " to 0x%08" PRIx32 " with the Function Mask", name, k, controls[k],
                           control);
    }
    if (machine_cfg_write(fd, capability + PCI_MSIX_FLAGS, 2, message, error, error_size) < 0)
        *status = -1;
    for (unsigned k = 0; *status == 0 && k < entries; ++k) {
        uint64_t entry = table + (uint64_t)k * ENTRY_SIZE;
        const uint32_t written[3] = {0xa5a5a5a4u ^ (k << 2), 0x5a5a5a5au ^ k, 0x3c3c3c3cu ^ k};
        uint32_t original[3], actual[3];
        for (unsigned field = 0; *status == 0 && field < 3; ++field)
            if (read32(entry + 4 * field, &original[field], error, error_size) < 0 ||
                machine_phys_write32(entry + 4 * field, written[field], error, error_size) < 0 ||
                read32(entry + 4 * field, &actual[field], error, error_size) < 0 ||
                machine_phys_write32(entry + 4 * field, original[field], error, error_size) < 0)
                *status = -1;
        static const char *const names[3] = {"Message Address", "Message Upper Address",
                                              "Message Data"};
        for (unsigned field = 0; *status == 0 && field < 3; ++field)
            if (actual[field] != written[field])
                MACHINE_REPORT(failures, "%s entry %u %s reads 0x%08" PRIx32 " after a write of"
                               " 0x%08" PRIx32, name, k, names[field], actual[field],
                               written[field]);
    }
    free(controls);
    return failures;
}

static unsigned check_function(const struct machine_function *function, int fd, char *error,
                               size_t error_size, int *status, int *found)
{
    const char *name = machine_pci_name(function);
    unsigned failures = 0, count = 0;
    uint8_t capability = 0, id;
    struct pci_cap_iterator iterator = {0};
    int position;
    while ((position = pci_cap_next(fd, &iterator, &id, error, error_size)) > 0)
        if (id == PCI_CAP_ID_MSIX && !count++)
            capability = (uint8_t)position;
    if (position < 0) {
        *status = -1;
        return 0;
    }
    if (count > 1)
        MACHINE_REPORT(failures, "%s has %u MSI-X Capabilities", name, count);
    if (!count)
        return failures;
    *found = 1;
    uint32_t message, table, pba, readback;
    if (machine_cfg_read(fd, capability + PCI_MSIX_FLAGS, 2, &message, error, error_size) < 0 ||
        machine_cfg_read(fd, capability + MSIX_TABLE, 4, &table, error, error_size) < 0 ||
        machine_cfg_read(fd, capability + MSIX_PBA, 4, &pba, error, error_size) < 0 ||
        machine_cfg_try(fd, capability + PCI_MSIX_FLAGS, 2, MSIX_RESERVED, MSIX_RESERVED,
                        &readback, error, error_size) < 0) {
        *status = -1;
        return failures;
    }
    if (message & MSIX_RESERVED)
        MACHINE_REPORT(failures, "%s Message Control 0x%04" PRIx32 " sets reserved bits 13:11",
                       name, message);
    else if (readback & MSIX_RESERVED)
        MACHINE_REPORT(failures, "%s Message Control keeps reserved bits 13:11 written as 1,"
                       " 0x%04" PRIx32, name, readback);
    unsigned entries = (message & MSIX_SIZE) + 1;
    struct structure structures[2] = {
        {"Table", table & 7, table & ~UINT32_C(7), (uint64_t)entries * ENTRY_SIZE, 0, 0},
        {"PBA", pba & 7, pba & ~UINT32_C(7), (entries + 63) / 64 * 8ull, 0, 0},
    };
    int usable[2];
    for (unsigned i = 0; i < 2; ++i) {
        usable[i] = check_structure(name, fd, function, &structures[i], &failures, error,
                                    error_size);
        if (usable[i] < 0) {
            *status = -1;
            return failures;
        }
    }
    if (usable[0] && usable[1] && structures[0].bir == structures[1].bir &&
        structures[0].offset < structures[1].offset + structures[1].length &&
        structures[1].offset < structures[0].offset + structures[0].length)
        MACHINE_REPORT(failures, "%s MSI-X Table 0x%" PRIx64 "+0x%" PRIx64 " overlaps the PBA"
                       " 0x%" PRIx64 "+0x%" PRIx64, name, structures[0].offset,
                       structures[0].length, structures[1].offset, structures[1].length);
    else if (usable[0] && usable[1] && !function->has_driver &&
             !(message & (PCI_MSIX_FLAGS_ENABLE | PCI_MSIX_FLAGS_MASKALL))) {
        pci_enable(function->path);
        if (machine_command_update(fd, 0, PCI_COMMAND_MEMORY, NULL, error, error_size) < 0) {
            *status = -1;
            return failures;
        }
        failures += check_entries(name, fd, capability, message,
                                  structures[0].start + structures[0].offset,
                                  structures[1].start + structures[1].offset, entries, error,
                                  error_size, status);
    }
    return failures;
}

static test_result_t msix_layout(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    size_t count;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0, found = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        int fd = pci_cfg_open(functions[i].path);
        if (fd < 0) {
            snprintf(error, sizeof(error), "cannot open %s/config", functions[i].path);
            status = -1;
            break;
        }
        failures += check_function(&functions[i], fd, error, sizeof(error), &status, &found);
        close(fd);
    }
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    if (!found)
        TSKIP("no function has an MSI-X Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0041, msix_layout,
                      "MSI-X structures lie in memory BARs and start with every vector masked",
                      MACHINE_PCIE_6_4, "7.7.2");
