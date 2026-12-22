/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0056: MAP with WRITE flag only (no READ).
 *
 * Spec 5.13.6.3 lists READ and WRITE as independent
 * permission bits, though a write-only mapping might not be
 * supported. Verify the device returns a defined status.
 *
 * Spec 5.13.6.3.
 */
#include "virtio/iommu_dma_helpers.h"

static test_result_t test_iommu_map_write_only(struct virtio_dev *dev,
                                               struct vring *vr)
{
    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    void *backing = rig_alloc_pages(1);
    struct virtio_iommu_req_attach *attach = rig_alloc_pages(1);
    struct virtio_iommu_req_map *req = rig_alloc_pages(1);
    const uint32_t domain = 0x5601;

    attach->head.type = VIRTIO_IOMMU_T_ATTACH;
    attach->domain = domain;
    attach->endpoint = endpoint;
    attach->tail.status = 0xFF;
    vv_desc(vr, 0, attach,
            (uint32_t)((uint8_t *)&attach->tail - (uint8_t *)attach),
            VRING_DESC_F_NEXT, 1);
    vv_desc(vr, 1, &attach->tail, sizeof(attach->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 0));
    if (attach->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("ATTACH status %u, expected S_OK", attach->tail.status);

    req->head.type   = VIRTIO_IOMMU_T_MAP;
    req->domain      = domain;
    req->virt_start  = 0xD0000;
    req->virt_end    = 0xD0FFF;
    req->phys_start  = rig_virt_to_phys(backing);
    req->flags       = VIRTIO_IOMMU_MAP_F_WRITE;
    req->tail.status = 0xFF;

    uint64_t req_phys = rig_virt_to_phys(req);
    size_t   in_len   = (size_t)((uint8_t *)&req->tail - (uint8_t *)req);

    vring_raw_set_desc(vr, 0, req_phys, in_len,
                       VRING_DESC_F_NEXT, 1);
    vring_raw_set_desc(vr, 1, req_phys + in_len, sizeof(req->tail),
                       VRING_DESC_F_WRITE, 0);

    VV_TRY(vv_submit_and_wait(dev, vr, 0));
    if (req->tail.status > VIRTIO_IOMMU_S_NOMEM)
        TFAIL("write-only MAP returned invalid status %u", req->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0056, VIRTIO_PCI_DEVICE_IOMMU, test_iommu_map_write_only,
              "Write-only MAP returns a valid status",
              VIRTIO_SPEC_V1_2, "5.13.6.3",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
