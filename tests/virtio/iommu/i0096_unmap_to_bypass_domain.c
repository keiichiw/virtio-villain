/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0096: UNMAP from a bypass mode domain.
 *
 * v1.4 5.13.6.6.2: the device should reject UNMAP on a bypass
 * domain with S_INVAL.
 */
#include "virtio/virtio_test.h"
#include "virtio/iommu_dma_helpers.h"

static test_result_t test(struct virtio_dev *dev, struct vring *vr)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_BYPASS_CONFIG) ||
        !virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_MAP_UNMAP))
        TSKIP("virtio-iommu requires BYPASS_CONFIG and MAP_UNMAP");

    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    struct virtio_iommu_req_attach *a = rig_alloc_pages(1);
    struct virtio_iommu_req_unmap  *u = rig_alloc_pages(1);

    a->head.type = VIRTIO_IOMMU_T_ATTACH;
    a->domain = 0x9601; a->endpoint = endpoint;
    a->flags = VIRTIO_IOMMU_ATTACH_F_BYPASS;
    a->tail.status = 0xFF;
    vv_desc(vr, 0, a, (uint32_t)((uint8_t *)&a->tail - (uint8_t *)a),
            VRING_DESC_F_NEXT, 1);
    vv_desc(vr, 1, &a->tail, sizeof(a->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 0));
    if (a->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("bypass attach status %u", a->tail.status);

    u->head.type = VIRTIO_IOMMU_T_UNMAP;
    u->domain = 0x9601;
    u->virt_start = 0; u->virt_end = 0xFFF;
    u->tail.status = 0xFF;
    vv_desc(vr, 2, u, (uint32_t)((uint8_t *)&u->tail - (uint8_t *)u),
            VRING_DESC_F_NEXT, 3);
    vv_desc(vr, 3, &u->tail, sizeof(u->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 2));
    if (u->tail.status != VIRTIO_IOMMU_S_INVAL)
        TFAIL("bypass unmap status %u, expected INVAL", u->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0096, VIRTIO_PCI_DEVICE_IOMMU, test,
              "UNMAP from a bypass mode domain",
              VIRTIO_SPEC_V1_4, "5.13.6.6.2",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_BYPASS_CONFIG) |
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
