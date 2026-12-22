/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0095: MAP boundary inside input_range.
 *
 * v1.4 5.13.6.5.1: virt range must lie within input_range.
 * MAP a single page at input_range.start of an attached
 * domain; this must succeed.
 */
#include "virtio/virtio_test.h"
#include "virtio/iommu_dma_helpers.h"

static test_result_t test(struct virtio_dev *dev, struct vring *vr)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_INPUT_RANGE) ||
        !virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_MAP_UNMAP))
        TSKIP("virtio-iommu requires INPUT_RANGE and MAP_UNMAP");

    if (!dev->device_cfg ||
        dev->device_cfg_length < sizeof(struct iommu_config))
        TFAIL("missing IOMMU input range configuration");
    volatile struct iommu_config *c = dev->device_cfg;
    uint64_t vs = c->input_range.start;
    if (c->input_range.end < vs || c->input_range.end - vs < PAGE_SIZE - 1 ||
        (vs & (PAGE_SIZE - 1)) || !(c->page_size_mask & PAGE_SIZE))
        TSKIP("IOMMU input range does not start with a usable 4 KiB page");

    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    void *backing = rig_alloc_pages(1);
    struct virtio_iommu_req_attach *a = rig_alloc_pages(1);
    struct virtio_iommu_req_map    *m = rig_alloc_pages(1);

    a->head.type = VIRTIO_IOMMU_T_ATTACH;
    a->domain = 0x9501; a->endpoint = endpoint; a->tail.status = 0xFF;
    vv_desc(vr, 0, a, (uint32_t)((uint8_t *)&a->tail - (uint8_t *)a),
            VRING_DESC_F_NEXT, 1);
    vv_desc(vr, 1, &a->tail, sizeof(a->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 0));
    if (a->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("attach status %u", a->tail.status);

    m->head.type = VIRTIO_IOMMU_T_MAP;
    m->domain = 0x9501;
    m->virt_start = vs;
    m->virt_end   = vs + PAGE_SIZE - 1;
    m->phys_start = rig_virt_to_phys(backing);
    m->flags = VIRTIO_IOMMU_MAP_F_READ;
    m->tail.status = 0xFF;

    vv_desc(vr, 2, m, (uint32_t)((uint8_t *)&m->tail - (uint8_t *)m),
            VRING_DESC_F_NEXT, 3);
    vv_desc(vr, 3, &m->tail, sizeof(m->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 2));
    if (m->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("map at input range start returned status %u", m->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0095, VIRTIO_PCI_DEVICE_IOMMU, test,
              "MAP single page at input_range.start",
              VIRTIO_SPEC_V1_4, "5.13.6.5.1",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_INPUT_RANGE) |
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
