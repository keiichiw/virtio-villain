/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0036: IOMMU MAP outside the device-advertised input range.
 *
 * If VIRTIO_IOMMU_F_INPUT_RANGE was offered, device config
 * exposes input_range.start/end. Submit a MAP whose virtual
 * range falls entirely above input_range.end (or below
 * input_range.start). Per spec 5.13.5.6 the device must reject
 * with VIRTIO_IOMMU_S_RANGE.
 *
 * Spec 5.13.4, 5.13.5.6.
 */
#include "virtio/iommu_dma_helpers.h"

static test_result_t test_iommu_map_above_input_range(struct virtio_dev *dev,
                                                      struct vring *vr)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_INPUT_RANGE) ||
        !virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_MAP_UNMAP))
        TSKIP("virtio-iommu requires INPUT_RANGE and MAP_UNMAP");
    if (!dev->device_cfg ||
        dev->device_cfg_length < sizeof(struct iommu_config))
        TFAIL("missing IOMMU input range configuration");

    volatile struct iommu_config *cfg = dev->device_cfg;
    uint64_t end = cfg->input_range.end;
    if (end >= UINT64_MAX - (PAGE_SIZE - 1) ||
        !(cfg->page_size_mask & PAGE_SIZE))
        TSKIP("IOMMU input range has no testable page beyond its end");
    uint64_t virt_start = (end | (PAGE_SIZE - 1)) + 1;
    if (virt_start > UINT64_MAX - (PAGE_SIZE - 1))
        TSKIP("IOMMU input range leaves no representable page beyond its end");

    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    void *backing = rig_alloc_pages(1);
    struct virtio_iommu_req_attach *attach = rig_alloc_pages(1);
    struct virtio_iommu_req_map *req = rig_alloc_pages(1);

    attach->head.type = VIRTIO_IOMMU_T_ATTACH;
    attach->domain = 0x3601;
    attach->endpoint = endpoint;
    attach->tail.status = 0xFF;
    vv_desc(vr, 0, attach,
            (uint32_t)((uint8_t *)&attach->tail - (uint8_t *)attach),
            VRING_DESC_F_NEXT, 1);
    vv_desc(vr, 1, &attach->tail, sizeof(attach->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 0));
    if (attach->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("attach status %u, expected S_OK", attach->tail.status);

    req->head.type   = VIRTIO_IOMMU_T_MAP;
    req->domain      = 0x3601;
    req->virt_start  = virt_start;
    req->virt_end    = virt_start + PAGE_SIZE - 1;
    req->phys_start  = rig_virt_to_phys(backing);
    req->flags       = VIRTIO_IOMMU_MAP_F_READ;
    req->tail.status = 0xFF;

    vv_desc(vr, 2, req, (uint32_t)((uint8_t *)&req->tail - (uint8_t *)req),
            VRING_DESC_F_NEXT, 3);
    vv_desc(vr, 3, &req->tail, sizeof(req->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 2));
    if (req->tail.status != VIRTIO_IOMMU_S_RANGE)
        TFAIL("MAP status %u, expected S_RANGE", req->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0036, VIRTIO_PCI_DEVICE_IOMMU, test_iommu_map_above_input_range,
              "Map above device input range",
              VIRTIO_SPEC_V1_2, "5.13.5.6",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_INPUT_RANGE) |
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
