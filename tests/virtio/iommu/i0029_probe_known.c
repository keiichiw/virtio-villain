/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0029: IOMMU PROBE for a known endpoint.
 *
 * Submit PROBE for the block endpoint with a properties area sized
 * from device configuration. The request must complete with S_OK
 * and return a valid first property type.
 *
 * Spec 5.13.6.5.
 */
#include <endian.h>

#include "virtio/iommu_dma_helpers.h"

#define PROBE_HEADER_LEN 72

static test_result_t test_iommu_probe_known(struct virtio_dev *dev,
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
    memset(properties, 0xAA, probe_size);
    struct virtio_iommu_req_tail *tail =
        (void *)(properties + probe_size);
    tail->status = 0xFF;

    uint64_t req_phys = rig_virt_to_phys(buf);
    vring_raw_set_desc(vr, 0, req_phys, PROBE_HEADER_LEN,
                       VRING_DESC_F_NEXT, 1);
    vring_raw_set_desc(vr, 1, req_phys + PROBE_HEADER_LEN,
                       probe_size + sizeof(*tail), VRING_DESC_F_WRITE, 0);

    VV_TRY(vv_submit_and_wait(dev, vr, 0));
    if (tail->status != VIRTIO_IOMMU_S_OK)
        TFAIL("PROBE returned status %u", tail->status);

    struct virtio_iommu_probe_property property;
    memcpy(&property, properties, sizeof(property));
    uint16_t type = le16toh(property.type) & VIRTIO_IOMMU_PROBE_T_MASK;
    if (type != VIRTIO_IOMMU_PROBE_T_NONE &&
        type != VIRTIO_IOMMU_PROBE_T_RESV_MEM)
        TFAIL("first PROBE property type %u is invalid", type);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0029, VIRTIO_PCI_DEVICE_IOMMU, test_iommu_probe_known,
              "Probe a known endpoint and read properties",
              VIRTIO_SPEC_V1_2, "5.13.6.5",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_PROBE), 0);
