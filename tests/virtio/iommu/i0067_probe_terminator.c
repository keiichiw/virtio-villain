/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0067: PROBE properties terminator parsing.
 *
 * Submit a valid PROBE and parse the properties buffer. Per spec
 * 5.13.6.5 the property list ends at an empty property or at the
 * end of the buffer.
 *
 * Spec 5.13.6.5.
 */
#include <endian.h>

#include "virtio/iommu_dma_helpers.h"

#define PROBE_HEADER_LEN 72

static test_result_t test_iommu_probe_terminator(struct virtio_dev *dev,
                                                 struct vring *vr)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_PROBE))
        TSKIP("virtio-iommu does not offer PROBE");
    if (!dev->device_cfg ||
        dev->device_cfg_length < sizeof(struct virtio_iommu_config))
        TFAIL("missing IOMMU probe configuration");

    volatile struct virtio_iommu_config *cfg = dev->device_cfg;
    uint32_t probe_size = cfg->probe_size;
    if (probe_size < sizeof(struct virtio_iommu_probe_property))
        TSKIP("IOMMU probe properties area is smaller than one TLV header");
    if (probe_size > (1U << 20))
        TSKIP("IOMMU probe properties area exceeds 1 MiB");

    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    uint64_t total_len = PROBE_HEADER_LEN + (uint64_t)probe_size +
                         sizeof(struct virtio_iommu_req_tail);
    uint8_t *buf = rig_alloc_pages((size_t)((total_len + PAGE_SIZE - 1) /
                                           PAGE_SIZE));
    memset(buf, 0, PROBE_HEADER_LEN);

    struct virtio_iommu_req_head *head = (void *)buf;
    head->type = VIRTIO_IOMMU_T_PROBE;
    *(uint32_t *)(buf + sizeof(*head)) = endpoint;

    uint8_t *properties = buf + PROBE_HEADER_LEN;
    memset(properties, 0xCC, probe_size);
    struct virtio_iommu_req_tail *tail =
        (void *)(properties + probe_size);
    tail->status = 0xFF;

    uint64_t req_phys = rig_virt_to_phys(buf);
    size_t out_len = probe_size + sizeof(*tail);
    vring_raw_set_desc(vr, 0, req_phys, PROBE_HEADER_LEN,
                       VRING_DESC_F_NEXT, 1);
    vring_raw_set_desc(vr, 1, req_phys + PROBE_HEADER_LEN, out_len,
                       VRING_DESC_F_WRITE, 0);

    VV_TRY(vv_submit_and_wait(dev, vr, 0));
    if (tail->status != VIRTIO_IOMMU_S_OK)
        TFAIL("PROBE status %u, expected S_OK", tail->status);

    uint32_t offset = 0;
    struct virtio_iommu_probe_property property;
    while (probe_size - offset >= sizeof(property)) {
        memcpy(&property, properties + offset, sizeof(property));
        uint16_t type = le16toh(property.type) & VIRTIO_IOMMU_PROBE_T_MASK;
        uint16_t length = le16toh(property.length);
        if (type == VIRTIO_IOMMU_PROBE_T_NONE)
            return TEST_PASS;
        if (sizeof(property) + length > probe_size - offset)
            TFAIL("PROBE property at offset %u exceeds probe_size", offset);
        offset += sizeof(property) + length;
    }
    while (offset < probe_size) {
        if (properties[offset++] != 0)
            TFAIL("PROBE property list ends with nonzero partial data");
    }
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0067, VIRTIO_PCI_DEVICE_IOMMU, test_iommu_probe_terminator,
              "Probe properties parsing",
              VIRTIO_SPEC_V1_2, "5.13.6.5",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_PROBE), 0);
