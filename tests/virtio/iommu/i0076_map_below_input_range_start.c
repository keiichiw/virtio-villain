/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0076: iommu_map_below_input_range_start
 *
 * Submit MAP whose virt_start is below the device reported
 * input_range start. Spec 5.13.6.3 says ranges outside the
 * advertised input_range must be rejected. The device must
 * return RANGE without panicking.
 */
#include "virtio/iommu_dma_helpers.h"

static test_result_t test_iommu_map_below_range(struct virtio_dev *dev,
                                                struct vring *vr)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_INPUT_RANGE) ||
        !virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_MAP_UNMAP))
        TSKIP("virtio-iommu requires INPUT_RANGE and MAP_UNMAP");
    if (!dev->device_cfg ||
        dev->device_cfg_length < sizeof(struct iommu_config))
        TFAIL("missing IOMMU input range configuration");

    volatile struct iommu_config *cfg = dev->device_cfg;
    uint64_t input_start = cfg->input_range.start;
    if (input_start < PAGE_SIZE || !(cfg->page_size_mask & PAGE_SIZE))
        TSKIP("IOMMU input range has no testable page below its start");
    uint64_t virt_start = (input_start - 1) & ~(PAGE_SIZE - 1);
    if (input_start - virt_start < PAGE_SIZE)
        TSKIP("IOMMU input range start is not preceded by a full page");

    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    void *backing = rig_alloc_pages(1);
    struct virtio_iommu_req_attach *attach = rig_alloc_pages(1);
    struct virtio_iommu_req_map *req = rig_alloc_pages(1);

    attach->head.type = VIRTIO_IOMMU_T_ATTACH;
    attach->domain = 0x7601;
    attach->endpoint = endpoint;
    attach->tail.status = 0xFF;
    vv_desc(vr, 0, attach,
            (uint32_t)((uint8_t *)&attach->tail - (uint8_t *)attach),
            VRING_DESC_F_NEXT, 1);
    vv_desc(vr, 1, &attach->tail, sizeof(attach->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 0));
    if (attach->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("attach status %u, expected S_OK", attach->tail.status);

    req->head.type = VIRTIO_IOMMU_T_MAP;
    req->domain = 0x7601;
    req->virt_start = virt_start;
    req->virt_end = virt_start + PAGE_SIZE - 1;
    req->phys_start = rig_virt_to_phys(backing);
    req->flags = VIRTIO_IOMMU_MAP_F_READ;
    req->tail.status = 0xFF;

    vv_desc(vr, 2, req, (uint32_t)((uint8_t *)&req->tail - (uint8_t *)req),
            VRING_DESC_F_NEXT, 3);
    vv_desc(vr, 3, &req->tail, sizeof(req->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 2));
    if (req->tail.status != VIRTIO_IOMMU_S_RANGE)
        TFAIL("MAP status %u, expected S_RANGE", req->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0076, VIRTIO_PCI_DEVICE_IOMMU, test_iommu_map_below_range,
              "MAP virt_start below device input_range start",
              VIRTIO_SPEC_V1_2, "5.13.6.3",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_INPUT_RANGE) |
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
