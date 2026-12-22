/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0055: MAP with MMIO flag without F_MMIO negotiated.
 *
 * Submit a MAP with MAP_F_MMIO set without negotiating F_MMIO
 * and verify the device remains responsive. Spec 5.13.6.3 says
 * the driver MUST NOT send this request but does not prescribe a
 * device status for this invalid driver behavior.
 *
 * Spec 5.13.6.3, 5.13.3.
 */
#include "virtio/virtio_test.h"
#include "virtio/virtio_iommu.h"

static test_result_t test_iommu_map_mmio_no_feature(struct virtio_dev *dev,
                                                    struct vring *vr)
{
    struct virtio_iommu_req_map *req = rig_alloc_pages(1);

    req->head.type   = VIRTIO_IOMMU_T_MAP;
    req->domain      = 0;
    req->virt_start  = 0xC0000;
    req->virt_end    = 0xC0FFF;
    req->phys_start  = 0x90000;
    req->flags       = VIRTIO_IOMMU_MAP_F_READ |
                       VIRTIO_IOMMU_MAP_F_MMIO;
    req->tail.status = 0xFF;

    uint64_t req_phys = rig_virt_to_phys(req);
    size_t   in_len   = (size_t)((uint8_t *)&req->tail - (uint8_t *)req);

    vring_raw_set_desc(vr, 0, req_phys, in_len,
                       VRING_DESC_F_NEXT, 1);
    vring_raw_set_desc(vr, 1, req_phys + in_len, sizeof(req->tail),
                       VRING_DESC_F_WRITE, 0);

    return vv_submit_and_wait(dev, vr, 0);
}

REGISTER_TEST_REQUIRES(I0055, VIRTIO_PCI_DEVICE_IOMMU, test_iommu_map_mmio_no_feature,
              "Map with MMIO flag without F_MMIO negotiated",
              VIRTIO_SPEC_V1_2, "5.13.6.3",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
