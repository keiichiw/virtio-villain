/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0049: IOMMU multiple non-overlapping MAPs in one batch.
 *
 * Submit two MAPs in the same domain at non-overlapping
 * virtual ranges. Both must succeed. Stresses the device
 * range table on the happy path.
 *
 * Spec 5.13.5.6.
 */
#include "virtio/iommu_dma_helpers.h"

static test_result_t test_iommu_two_maps(struct virtio_dev *dev,
                                         struct vring *vr)
{
    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    void *backing1 = rig_alloc_pages(1);
    void *backing2 = rig_alloc_pages(1);
    struct virtio_iommu_req_attach *attach = rig_alloc_pages(1);
    struct virtio_iommu_req_map *r1 = rig_alloc_pages(1);
    struct virtio_iommu_req_map *r2 = rig_alloc_pages(1);
    const uint32_t domain = 0x4901;

    attach->head.type = VIRTIO_IOMMU_T_ATTACH;
    attach->domain = domain;
    attach->endpoint = endpoint;
    attach->tail.status = 0xFF;
    r1->head.type   = VIRTIO_IOMMU_T_MAP;
    r1->domain      = domain;
    r1->virt_start  = 0x70000;
    r1->virt_end    = 0x70FFF;
    r1->phys_start  = rig_virt_to_phys(backing1);
    r1->flags       = VIRTIO_IOMMU_MAP_F_READ;
    r1->tail.status = 0xFF;

    *r2 = *r1;
    r2->virt_start = 0x71000;
    r2->virt_end   = 0x71FFF;
    r2->phys_start = rig_virt_to_phys(backing2);

    uint64_t attach_phys = rig_virt_to_phys(attach);
    uint64_t r1_phys = rig_virt_to_phys(r1);
    uint64_t r2_phys = rig_virt_to_phys(r2);
    size_t attach_in = (size_t)((uint8_t *)&attach->tail - (uint8_t *)attach);
    size_t   in_len  = (size_t)((uint8_t *)&r1->tail - (uint8_t *)r1);

    vring_raw_set_desc(vr, 0, attach_phys, attach_in,
                       VRING_DESC_F_NEXT, 1);
    vring_raw_set_desc(vr, 1, attach_phys + attach_in, sizeof(attach->tail),
                       VRING_DESC_F_WRITE, 0);
    vring_raw_set_desc(vr, 2, r1_phys, in_len,
                       VRING_DESC_F_NEXT, 3);
    vring_raw_set_desc(vr, 3, r1_phys + in_len, sizeof(r1->tail),
                       VRING_DESC_F_WRITE, 0);
    vring_raw_set_desc(vr, 4, r2_phys, in_len,
                       VRING_DESC_F_NEXT, 5);
    vring_raw_set_desc(vr, 5, r2_phys + in_len, sizeof(r2->tail),
                       VRING_DESC_F_WRITE, 0);

    vring_raw_set_avail(vr, 0, 0);
    vring_raw_set_avail(vr, 1, 2);
    vring_raw_set_avail(vr, 2, 4);
    vring_raw_set_avail_idx(vr, 3);

    VV_TRY(vv_kick_and_wait_n(dev, vr, 0, 3, VV_TIMEOUT_MS));
    if (attach->tail.status != VIRTIO_IOMMU_S_OK ||
        r1->tail.status != VIRTIO_IOMMU_S_OK ||
        r2->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("ATTACH, MAP statuses %u, %u, %u",
              attach->tail.status, r1->tail.status, r2->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0049, VIRTIO_PCI_DEVICE_IOMMU, test_iommu_two_maps,
              "Two non-overlapping MAPs succeed",
              VIRTIO_SPEC_V1_2, "5.13.5.6",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
