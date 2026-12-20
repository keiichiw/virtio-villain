/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0001: The VIOT describes the virtio-iommu and exactly its endpoints.
 *
 * ACPI 6.6 section 5.2.33 gives the VIOT revision 1, reserved fields that
 * must be zero, nodes aligned on eight bytes and a fixed length per node
 * type. A virtio-pci IOMMU node holds the PCI address of the virtio-iommu,
 * and PCI Range nodes lead endpoints to it through their Output Node, with
 * an endpoint ID derived from segment and BDF. The sidecar attaches the
 * functions that it lists in machine.viot, as whole segments or single
 * functions, to a virtio-iommu. The IOMMU node must name a virtio-iommu
 * function. Every listed function other than host bridges and the IOMMU
 * must lie in a range that leads to the IOMMU, no other function may lie in
 * such a range and endpoint IDs must be unique per IOMMU.
 */
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/pci.h"

#define VIOT_NODES 48
#define VIOT_REVISION 1
#define MAX_NODES 128
#define MAX_LISTED 16
#define VIOT_PCI_RANGE 1
#define VIOT_MMIO_ENDPOINT 2
#define VIOT_VIRTIO_PCI 3
#define VIOT_VIRTIO_MMIO 4
#define VIRTIO_VENDOR 0x1af4
#define VIRTIO_IOMMU_DEVICE 0x1057

struct range {
    uint32_t endpoint;
    uint16_t segment_start, segment_end, bdf_start, bdf_end, output;
};

struct iommu {
    uint16_t offset, segment, bdf;
    int pci;
};

struct viot {
    struct range ranges[MAX_NODES];
    size_t range_count;
    struct iommu iommus[MAX_NODES];
    size_t iommu_count;
};

struct listed {
    unsigned segment, bus, device, function;
    int whole;
};

static uint16_t le16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] | bytes[1] << 8);
}

static uint32_t le32(const uint8_t *bytes)
{
    uint32_t value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

static int zero(const uint8_t *bytes, size_t length)
{
    for (size_t i = 0; i < length; ++i)
        if (bytes[i])
            return 0;
    return 1;
}

static const struct iommu *iommu_at(const struct viot *viot, uint16_t offset)
{
    for (size_t i = 0; i < viot->iommu_count; ++i)
        if (viot->iommus[i].offset == offset)
            return &viot->iommus[i];
    return NULL;
}

static void parse_viot(struct viot *viot, const uint8_t *table, size_t size, unsigned *failures)
{
    const struct acpi_header *header = (const void *)table;
    if (header->revision != VIOT_REVISION)
        MACHINE_REPORT(*failures, "VIOT revision is %u, ACPI 6.6 defines %u", header->revision,
                       VIOT_REVISION);
    if (size < VIOT_NODES) {
        MACHINE_REPORT(*failures, "VIOT of %zu bytes has no room for its header", size);
        return;
    }
    if (!zero(table + 40, 8))
        MACHINE_REPORT(*failures, "VIOT header reserved bytes are not zero");
    unsigned count = le16(table + 36);
    size_t offset = le16(table + 38);
    for (unsigned i = 0; i < count; ++i) {
        if (offset % 8)
            MACHINE_REPORT(*failures, "VIOT node %u at offset %zu is not aligned on eight bytes",
                           i, offset);
        if (offset + 4 > size || le16(table + offset + 2) < 4 ||
            offset + le16(table + offset + 2) > size) {
            MACHINE_REPORT(*failures, "VIOT node %u at offset %zu overruns the table of %zu"
                           " bytes", i, offset, size);
            return;
        }
        const uint8_t *node = table + offset;
        unsigned type = node[0], length = le16(node + 2);
        unsigned expected = type == VIOT_PCI_RANGE || type == VIOT_MMIO_ENDPOINT ? 24 :
                            type == VIOT_VIRTIO_PCI || type == VIOT_VIRTIO_MMIO ? 16 : 0;
        if (!expected) {
            MACHINE_REPORT(*failures, "VIOT node %u has reserved type %u", i, type);
        } else if (length != expected) {
            MACHINE_REPORT(*failures, "VIOT node %u of type %u has length %u instead of %u", i,
                           type, length, expected);
        } else if (type == VIOT_PCI_RANGE) {
            if (!zero(node + 18, 6))
                MACHINE_REPORT(*failures, "VIOT PCI Range node %u has nonzero reserved bytes", i);
            if (viot->range_count < MAX_NODES)
                viot->ranges[viot->range_count++] = (struct range){
                    .endpoint = le32(node + 4), .segment_start = le16(node + 8),
                    .segment_end = le16(node + 10), .bdf_start = le16(node + 12),
                    .bdf_end = le16(node + 14), .output = le16(node + 16)};
        } else if ((type == VIOT_MMIO_ENDPOINT && (node[1] || !zero(node + 18, 6))) ||
                   (type == VIOT_VIRTIO_PCI && (node[1] || !zero(node + 8, 8))) ||
                   (type == VIOT_VIRTIO_MMIO && (node[1] || !zero(node + 4, 4)))) {
            MACHINE_REPORT(*failures, "VIOT node %u of type %u has nonzero reserved bytes", i,
                           type);
        }
        if (expected && length == expected &&
            (type == VIOT_VIRTIO_PCI || type == VIOT_VIRTIO_MMIO) &&
            viot->iommu_count < MAX_NODES)
            viot->iommus[viot->iommu_count++] = (struct iommu){
                .offset = (uint16_t)offset, .segment = le16(node + 4), .bdf = le16(node + 6),
                .pci = type == VIOT_VIRTIO_PCI};
        offset += length;
    }
}

static uint32_t function_id(const struct machine_function *function)
{
    char path[96];
    uint32_t id = UINT32_MAX;
    snprintf(path, sizeof(path), "%s/config", function->path);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0 && pread(fd, &id, sizeof(id), 0) != sizeof(id))
        id = UINT32_MAX;
    if (fd >= 0)
        close(fd);
    return id;
}

static uint16_t bdf_of(const struct machine_function *function)
{
    return (uint16_t)(function->bus << 8 | function->device << 3 | function->function);
}

static int is_iommu(const struct viot *viot, const struct machine_function *function)
{
    for (size_t i = 0; i < viot->iommu_count; ++i)
        if (viot->iommus[i].pci && viot->iommus[i].segment == function->domain &&
            viot->iommus[i].bdf == bdf_of(function))
            return 1;
    return 0;
}

static const struct range *range_of(const struct viot *viot,
                                    const struct machine_function *function)
{
    uint16_t bdf = bdf_of(function);
    for (size_t i = 0; i < viot->range_count; ++i) {
        const struct range *range = &viot->ranges[i];
        if (range->segment_start <= function->domain && function->domain <= range->segment_end &&
            range->bdf_start <= bdf && bdf <= range->bdf_end)
            return range;
    }
    return NULL;
}

static uint32_t endpoint_of(const struct range *range, const struct machine_function *function)
{
    return ((uint32_t)(function->domain - range->segment_start) << 16) + bdf_of(function) -
           range->bdf_start + range->endpoint;
}

static int parse_listed(struct listed *listed, size_t *count, char *error, size_t size)
{
    char value[256];
    *count = 0;
    if (!machine_parameter("viot", value, sizeof(value))) {
        snprintf(error, size, "the sidecar passed no machine.viot functions");
        return -1;
    }
    for (char *entry = strtok(value, ","); entry; entry = strtok(NULL, ",")) {
        struct listed item = {0};
        char extra;
        if (sscanf(entry, "%x:%x:%x.%x%c", &item.segment, &item.bus, &item.device,
                   &item.function, &extra) != 4) {
            item.whole = sscanf(entry, "%x%c", &item.segment, &extra) == 1;
            if (!item.whole) {
                snprintf(error, size, "malformed machine.viot entry %s", entry);
                return -1;
            }
        }
        if (*count < MAX_LISTED)
            listed[(*count)++] = item;
    }
    return 0;
}

static int translated(const struct listed *listed, size_t count,
                      const struct machine_function *function)
{
    for (size_t i = 0; i < count; ++i)
        if (listed[i].segment == function->domain &&
            (listed[i].whole || (listed[i].bus == function->bus &&
                                 listed[i].device == function->device &&
                                 listed[i].function == function->function)))
            return 1;
    return 0;
}

static void check_endpoints(const struct viot *viot, const struct listed *listed,
                            size_t listed_count, const struct machine_function *functions,
                            size_t count, unsigned *failures)
{
    for (size_t i = 0; i < viot->range_count; ++i)
        if (!iommu_at(viot, viot->ranges[i].output))
            MACHINE_REPORT(*failures, "VIOT PCI Range %04x:%04x-%04x:%04x leads to offset %u,"
                           " where no IOMMU node starts", viot->ranges[i].segment_start,
                           viot->ranges[i].bdf_start, viot->ranges[i].segment_end,
                           viot->ranges[i].bdf_end, viot->ranges[i].output);
    for (size_t i = 0; i < count; ++i) {
        const struct machine_function *function = &functions[i];
        const struct range *range = range_of(viot, function);
        int iommu = is_iommu(viot, function);
        int host_bridge = function->class_code >> 8 == PCI_CLASS_HOST_BRIDGE;
        int expected = translated(listed, listed_count, function) && !iommu && !host_bridge;
        if (iommu && range)
            printf(RIG_TAG "-note the VIOT range of %s covers the IOMMU itself\n",
                   machine_pci_name(function));
        if (expected && (!range || !iommu_at(viot, range->output)))
            MACHINE_REPORT(*failures, "%s is behind the IOMMU, but no VIOT range leads it there",
                           machine_pci_name(function));
        if (!expected && !iommu && !host_bridge && range)
            MACHINE_REPORT(*failures, "a VIOT range covers %s, which is not behind the IOMMU",
                           machine_pci_name(function));
        for (size_t j = 0; range && !iommu && j < i; ++j) {
            const struct range *other = range_of(viot, &functions[j]);
            if (other && other->output == range->output && !is_iommu(viot, &functions[j]) &&
                endpoint_of(other, &functions[j]) == endpoint_of(range, function))
                MACHINE_REPORT(*failures, "%s and %s share endpoint ID 0x%" PRIx32,
                               machine_pci_name(&functions[j]), machine_pci_name(function),
                               endpoint_of(range, function));
        }
    }
}

static test_result_t viot(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    static struct viot viot;
    struct listed listed[MAX_LISTED];
    struct machine_function *functions;
    size_t listed_count, count, size;
    if (!machine_host_available())
        TSKIP("the sidecar cannot attach a virtio-iommu on this VMM");
    if (parse_listed(listed, &listed_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (access("/sys/firmware/acpi/tables/VIOT", F_OK))
        TFAIL("no VIOT although the VMM has a virtio-iommu");
    uint8_t *table = machine_acpi_sysfs_table("VIOT", &size, error, sizeof(error));
    if (!table)
        TINFRA("%s", error);
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0) {
        free(table);
        TINFRA("%s", error);
    }
    unsigned failures = 0;
    parse_viot(&viot, table, size, &failures);
    free(table);
    if (!viot.iommu_count)
        MACHINE_REPORT(failures, "the VIOT describes no virtio-iommu");
    for (size_t i = 0; i < viot.iommu_count; ++i) {
        const struct iommu *iommu = &viot.iommus[i];
        if (!iommu->pci)
            continue;
        const struct machine_function *found = NULL;
        for (size_t j = 0; j < count; ++j)
            if (functions[j].domain == iommu->segment && bdf_of(&functions[j]) == iommu->bdf)
                found = &functions[j];
        uint32_t id = found ? function_id(found) : UINT32_MAX;
        printf(RIG_TAG "-note virtio-pci IOMMU node at %04x:%02x:%02x.%x\n", iommu->segment,
               iommu->bdf >> 8, (iommu->bdf >> 3) & 0x1f, iommu->bdf & 7);
        if (id != (VIRTIO_IOMMU_DEVICE << 16 | VIRTIO_VENDOR))
            MACHINE_REPORT(failures, "the VIOT IOMMU node names %04x:%02x:%02x.%x, which has ID"
                           " 0x%08" PRIx32 " rather than a virtio-iommu", iommu->segment,
                           iommu->bdf >> 8, (iommu->bdf >> 3) & 0x1f, iommu->bdf & 7, id);
    }
    check_endpoints(&viot, listed, listed_count, functions, count, &failures);
    free(functions);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0001, viot, "The VIOT describes the virtio-iommu and exactly its endpoints",
                      MACHINE_ACPI_6_6, "5.2.33");
