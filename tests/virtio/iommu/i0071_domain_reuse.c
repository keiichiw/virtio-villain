/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0071: domain reused by second endpoint after detach
 *
 * Spec 5.13.5 allows a domain to be shared between endpoints. Run
 * the sequence ATTACH(ep0) MAP UNMAP DETACH(ep0) ATTACH(ep1) MAP
 * UNMAP DETACH(ep1) all targeting the same domain id. Each step
 * after the first detach exercises domain reuse semantics where a
 * VMM that ties domain state to the first endpoint will trip up.
 */
#include "virtio/iommu_dma_helpers.h"

static test_result_t test_iommu_domain_reuse(struct virtio_dev *dev,
                                             struct vring *vr)
{
    struct virtio_dev blk, net;
    if (virtio_pci_find(VIRTIO_PCI_DEVICE_BLK, &blk) < 0 ||
        virtio_pci_find(VIRTIO_PCI_DEVICE_NET, &net) < 0)
        TSKIP("test requires virtio-blk and virtio-net endpoints");
    if (!virtio_pci_feature_offered(&blk, VIRTIO_F_ACCESS_PLATFORM) ||
        !virtio_pci_feature_offered(&net, VIRTIO_F_ACCESS_PLATFORM))
        TSKIP("both endpoints must be behind the platform IOMMU");

    uint32_t ep0, ep1;
    VV_TRY(iommu_pci_endpoint(blk.slot, &ep0));
    VV_TRY(iommu_pci_endpoint(net.slot, &ep1));

    uint64_t virt0 = 0x80000, virt1 = 0x90000;
    if (virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_INPUT_RANGE)) {
        if (!dev->device_cfg ||
            dev->device_cfg_length < sizeof(struct iommu_config))
            TFAIL("missing IOMMU input range configuration");
        volatile struct iommu_config *cfg = dev->device_cfg;
        virt0 = cfg->input_range.start;
        if ((virt0 & (PAGE_SIZE - 1)) ||
            !(cfg->page_size_mask & PAGE_SIZE) ||
            cfg->input_range.end < virt0 ||
            cfg->input_range.end - virt0 < 2 * PAGE_SIZE - 1)
            TSKIP("IOMMU input range has no two usable pages");
        virt1 = virt0 + PAGE_SIZE;
    }

    uint32_t dom = 9;
    if (virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_DOMAIN_RANGE)) {
        if (!dev->device_cfg ||
            dev->device_cfg_length < sizeof(struct iommu_config))
            TFAIL("missing IOMMU domain range configuration");
        volatile struct iommu_config *cfg = dev->device_cfg;
        dom = cfg->domain_range.start;
        if (dom == 0)
            dom++;
        if (dom > cfg->domain_range.end)
            TSKIP("IOMMU domain range has no nonzero domain");
    }

    void *backing0 = rig_alloc_pages(1);
    void *backing1 = rig_alloc_pages(1);
    struct virtio_iommu_req_attach *a0 = rig_alloc_pages(1);
    struct virtio_iommu_req_map    *m0 = rig_alloc_pages(1);
    struct virtio_iommu_req_unmap  *u0 = rig_alloc_pages(1);
    struct virtio_iommu_req_detach *d0 = rig_alloc_pages(1);
    struct virtio_iommu_req_attach *a1 = rig_alloc_pages(1);
    struct virtio_iommu_req_map    *m1 = rig_alloc_pages(1);
    struct virtio_iommu_req_unmap  *u1 = rig_alloc_pages(1);
    struct virtio_iommu_req_detach *d1 = rig_alloc_pages(1);
    memset(a0, 0, sizeof(*a0)); memset(m0, 0, sizeof(*m0));
    memset(u0, 0, sizeof(*u0)); memset(d0, 0, sizeof(*d0));
    memset(a1, 0, sizeof(*a1)); memset(m1, 0, sizeof(*m1));
    memset(u1, 0, sizeof(*u1)); memset(d1, 0, sizeof(*d1));

    a0->head.type = VIRTIO_IOMMU_T_ATTACH;
    a0->domain = dom; a0->endpoint = ep0; a0->tail.status = 0xFF;
    m0->head.type = VIRTIO_IOMMU_T_MAP;
    m0->domain = dom; m0->virt_start = virt0;
    m0->virt_end = virt0 + PAGE_SIZE - 1;
    m0->phys_start = rig_virt_to_phys(backing0);
    m0->flags = VIRTIO_IOMMU_MAP_F_READ | VIRTIO_IOMMU_MAP_F_WRITE;
    m0->tail.status = 0xFF;
    u0->head.type = VIRTIO_IOMMU_T_UNMAP;
    u0->domain = dom; u0->virt_start = virt0;
    u0->virt_end = virt0 + PAGE_SIZE - 1;
    u0->tail.status = 0xFF;
    d0->head.type = VIRTIO_IOMMU_T_DETACH;
    d0->domain = dom; d0->endpoint = ep0; d0->tail.status = 0xFF;

    a1->head.type = VIRTIO_IOMMU_T_ATTACH;
    a1->domain = dom; a1->endpoint = ep1; a1->tail.status = 0xFF;
    m1->head.type = VIRTIO_IOMMU_T_MAP;
    m1->domain = dom; m1->virt_start = virt1;
    m1->virt_end = virt1 + PAGE_SIZE - 1;
    m1->phys_start = rig_virt_to_phys(backing1);
    m1->flags = VIRTIO_IOMMU_MAP_F_READ | VIRTIO_IOMMU_MAP_F_WRITE;
    m1->tail.status = 0xFF;
    u1->head.type = VIRTIO_IOMMU_T_UNMAP;
    u1->domain = dom; u1->virt_start = virt1;
    u1->virt_end = virt1 + PAGE_SIZE - 1;
    u1->tail.status = 0xFF;
    d1->head.type = VIRTIO_IOMMU_T_DETACH;
    d1->domain = dom; d1->endpoint = ep1; d1->tail.status = 0xFF;

    const struct {
        void *req;
        uint32_t len;
    } steps[] = {
        {a0, sizeof(*a0)}, {m0, sizeof(*m0)},
        {u0, sizeof(*u0)}, {d0, sizeof(*d0)},
        {a1, sizeof(*a1)}, {m1, sizeof(*m1)},
        {u1, sizeof(*u1)}, {d1, sizeof(*d1)},
    };

    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        uint32_t in_len = steps[i].len - sizeof(struct virtio_iommu_req_tail);
        uint8_t *req = steps[i].req;
        struct virtio_iommu_req_tail *tail = (void *)(req + in_len);
        vv_desc(vr, 0, req, in_len, VRING_DESC_F_NEXT, 1);
        vv_desc(vr, 1, tail, sizeof(*tail), VRING_DESC_F_WRITE, 0);
        VV_TRY(vv_submit_and_wait(dev, vr, 0));
        if (tail->status != VIRTIO_IOMMU_S_OK)
            TFAIL("IOMMU request %zu returned status %u, expected S_OK",
                  i + 1, tail->status);
    }
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0071, VIRTIO_PCI_DEVICE_IOMMU, test_iommu_domain_reuse,
              "Same domain shared between two endpoints sequentially",
              VIRTIO_SPEC_V1_2, "5.13.5",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_MAP_UNMAP), 0);
