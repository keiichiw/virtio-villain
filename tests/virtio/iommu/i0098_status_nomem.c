/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0098: MAP a 2 MB range with input_range too small.
 *
 * v1.4 5.13.6.3: a MAP exceeding the device input_range must
 * be rejected. Submit a 2 MB MAP at virt_start = 0 in a fresh
 * domain.
 */
#include "virtio/iommu_dma_helpers.h"

static test_result_t test(struct virtio_dev *dev, struct vring *vr)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_INPUT_RANGE) ||
        !virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_MAP_UNMAP))
        TSKIP("virtio-iommu requires INPUT_RANGE and MAP_UNMAP");
    if (!dev->device_cfg ||
        dev->device_cfg_length < sizeof(struct iommu_config))
        TFAIL("missing IOMMU input range configuration");

    volatile struct iommu_config *cfg = dev->device_cfg;
    uint64_t start = cfg->input_range.start;
    uint64_t end = cfg->input_range.end;
    const uint64_t map_size = 2ULL << 20;
    if (!(cfg->page_size_mask & PAGE_SIZE) || end < start ||
        end - start >= map_size - 1 || (start & (PAGE_SIZE - 1)) ||
        start > UINT64_MAX - (map_size - 1))
        TSKIP("IOMMU input range does not fit the tested 2 MB MAP");

    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    void *backing = rig_alloc_pages(map_size / PAGE_SIZE);
    struct virtio_iommu_req_attach *a = rig_alloc_pages(1);
    struct virtio_iommu_req_map    *m = rig_alloc_pages(1);

    a->head.type = VIRTIO_IOMMU_T_ATTACH;
    a->domain = 0x9801; a->endpoint = endpoint; a->tail.status = 0xFF;
    vv_desc(vr, 0, a, (uint32_t)((uint8_t *)&a->tail - (uint8_t *)a),
            VRING_DESC_F_NEXT, 1);
    vv_desc(vr, 1, &a->tail, sizeof(a->tail), VRING_DESC_F_WRITE, 0);
    vring_raw_set_avail(vr, 0, 0);
    vring_raw_set_avail_idx(vr, 1);
    test_result_t r = vv_kick_and_wait(dev, vr, 0, VV_TIMEOUT_MS);
    if (r != TEST_PASS) return r;
    if (a->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("attach status %u, expected S_OK", a->tail.status);

    m->head.type = VIRTIO_IOMMU_T_MAP;
    m->domain = 0x9801;
    m->virt_start = start;
    m->virt_end = start + map_size - 1;
    m->phys_start = rig_virt_to_phys(backing);
    m->flags = VIRTIO_IOMMU_MAP_F_READ;
    m->tail.status = 0xFF;

    vv_desc(vr, 2, m, (uint32_t)((uint8_t *)&m->tail - (uint8_t *)m),
            VRING_DESC_F_NEXT, 3);
    vv_desc(vr, 3, &m->tail, sizeof(m->tail), VRING_DESC_F_WRITE, 0);
    vring_raw_set_avail(vr, 1, 2);
    vring_raw_set_avail_idx(vr, 2);
    r = vv_kick_and_wait(dev, vr, 0, VV_TIMEOUT_MS);
    if (r != TEST_PASS) return r;
    if (m->tail.status != VIRTIO_IOMMU_S_RANGE)
        TFAIL("2 MB MAP status %u, expected S_RANGE", m->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0098, VIRTIO_PCI_DEVICE_IOMMU, test,
              "2 MB MAP beyond input_range",
              VIRTIO_SPEC_V1_4, "5.13.6.3",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_INPUT_RANGE) |
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
