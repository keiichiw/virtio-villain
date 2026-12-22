/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0091: MAP into a bypass mode domain must be rejected.
 *
 * v1.4 5.13.6.5.2: when a domain is attached in bypass mode,
 * adding mappings to it is meaningless. The device must
 * reject MAP requests targeting a bypass domain.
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
    void *backing = rig_alloc_pages(1);
    struct virtio_iommu_req_attach *a = rig_alloc_pages(1);
    struct virtio_iommu_req_map    *m = rig_alloc_pages(1);

    a->head.type = VIRTIO_IOMMU_T_ATTACH;
    a->domain = 0x9001;
    a->endpoint = endpoint;
    a->flags = VIRTIO_IOMMU_ATTACH_F_BYPASS;
    a->tail.status = 0xFF;

    vv_desc(vr, 0, a, (uint32_t)((uint8_t *)&a->tail - (uint8_t *)a),
            VRING_DESC_F_NEXT, 1);
    vv_desc(vr, 1, &a->tail, sizeof(a->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 0));
    if (a->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("bypass attach status %u", a->tail.status);

    m->head.type = VIRTIO_IOMMU_T_MAP;
    m->domain = 0x9001;
    m->virt_start = 0;
    m->virt_end = 0xFFF;
    m->phys_start = rig_virt_to_phys(backing);
    m->flags = VIRTIO_IOMMU_MAP_F_READ;
    m->tail.status = 0xFF;

    vv_desc(vr, 2, m, (uint32_t)((uint8_t *)&m->tail - (uint8_t *)m),
            VRING_DESC_F_NEXT, 3);
    vv_desc(vr, 3, &m->tail, sizeof(m->tail), VRING_DESC_F_WRITE, 0);
    VV_TRY(vv_submit_and_wait(dev, vr, 2));
    if (m->tail.status != VIRTIO_IOMMU_S_INVAL)
        TFAIL("bypass map status %u, expected INVAL", m->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0091, VIRTIO_PCI_DEVICE_IOMMU, test,
              "MAP into a bypass mode domain",
              VIRTIO_SPEC_V1_4, "5.13.6.5.2",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_BYPASS_CONFIG) |
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
