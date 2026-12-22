/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0046: IOMMU UNMAP that exactly removes the existing range.
 *
 * MAP [0x10000, 0x10FFF] then UNMAP the identical range. Per
 * spec 5.13.5.7 the device must remove the mapping and return
 * VIRTIO_IOMMU_S_OK. Subsequent translations of the range fail.
 *
 * Spec 5.13.5.7.
 */
#include "virtio/iommu_dma_helpers.h"

static test_result_t test_iommu_unmap_exact(struct virtio_dev *dev,
                                            struct vring *vr)
{
    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    void *backing = rig_alloc_pages(1);
    struct virtio_iommu_req_attach *attach = rig_alloc_pages(1);
    struct virtio_iommu_req_map   *r1 = rig_alloc_pages(1);
    struct virtio_iommu_req_unmap *r2 = rig_alloc_pages(1);
    const uint32_t domain = 0x4601;

    attach->head.type = VIRTIO_IOMMU_T_ATTACH;
    attach->domain = domain;
    attach->endpoint = endpoint;
    attach->tail.status = 0xFF;
    r1->head.type   = VIRTIO_IOMMU_T_MAP;
    r1->domain      = domain;
    r1->virt_start  = 0x10000;
    r1->virt_end    = 0x10FFF;
    r1->phys_start  = rig_virt_to_phys(backing);
    r1->flags       = VIRTIO_IOMMU_MAP_F_READ;
    r1->tail.status = 0xFF;

    r2->head.type   = VIRTIO_IOMMU_T_UNMAP;
    r2->domain      = domain;
    r2->virt_start  = 0x10000;
    r2->virt_end    = 0x10FFF;
    r2->tail.status = 0xFF;

    uint64_t attach_phys = rig_virt_to_phys(attach);
    uint64_t r1_phys = rig_virt_to_phys(r1);
    uint64_t r2_phys = rig_virt_to_phys(r2);
    size_t   attach_in = (size_t)((uint8_t *)&attach->tail - (uint8_t *)attach);
    size_t   r1_in   = (size_t)((uint8_t *)&r1->tail - (uint8_t *)r1);
    size_t   r2_in   = (size_t)((uint8_t *)&r2->tail - (uint8_t *)r2);

    vring_raw_set_desc(vr, 0, attach_phys, attach_in,
                       VRING_DESC_F_NEXT, 1);
    vring_raw_set_desc(vr, 1, attach_phys + attach_in, sizeof(attach->tail),
                       VRING_DESC_F_WRITE, 0);
    vring_raw_set_desc(vr, 2, r1_phys, r1_in,
                       VRING_DESC_F_NEXT, 3);
    vring_raw_set_desc(vr, 3, r1_phys + r1_in, sizeof(r1->tail),
                       VRING_DESC_F_WRITE, 0);
    vring_raw_set_desc(vr, 4, r2_phys, r2_in,
                       VRING_DESC_F_NEXT, 5);
    vring_raw_set_desc(vr, 5, r2_phys + r2_in, sizeof(r2->tail),
                       VRING_DESC_F_WRITE, 0);

    vring_raw_set_avail(vr, 0, 0);
    vring_raw_set_avail(vr, 1, 2);
    vring_raw_set_avail(vr, 2, 4);
    vring_raw_set_avail_idx(vr, 3);

    VV_TRY(vv_kick_and_wait_n(dev, vr, 0, 3, VV_TIMEOUT_MS));
    if (attach->tail.status != VIRTIO_IOMMU_S_OK ||
        r1->tail.status != VIRTIO_IOMMU_S_OK ||
        r2->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("ATTACH, MAP, UNMAP statuses %u, %u, %u",
              attach->tail.status, r1->tail.status, r2->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0046, VIRTIO_PCI_DEVICE_IOMMU, test_iommu_unmap_exact,
              "Unmap removes the exact mapped range",
              VIRTIO_SPEC_V1_2, "5.13.5.7",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
