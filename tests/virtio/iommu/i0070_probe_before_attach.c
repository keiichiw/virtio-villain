/* SPDX-License-Identifier: Apache-2.0 */
/*
 * I0070: probe before attach lifecycle
 *
 * Spec 5.13.5 lists PROBE as the first operation a driver performs
 * to discover endpoint capabilities before it ATTACHes the
 * endpoint to a domain. Submit PROBE then ATTACH then DETACH in a
 * single batch and verify all three succeed. A VMM that requires
 * the endpoint to already be attached before allowing PROBE will
 * reject the first request.
 */
#include "virtio/virtio_test.h"
#include "virtio/iommu_dma_helpers.h"

static test_result_t test_iommu_probe_before_attach(struct virtio_dev *dev,
                                                    struct vring *vr)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_IOMMU_F_PROBE))
        TSKIP("virtio-iommu does not offer PROBE");
    if (!dev->device_cfg ||
        dev->device_cfg_length < offsetof(struct virtio_iommu_config, bypass))
        TFAIL("missing IOMMU probe configuration");
    volatile struct virtio_iommu_config *cfg = dev->device_cfg;
    size_t p_in = offsetof(struct virtio_iommu_req_probe, properties);
    uint32_t probe_size = cfg->probe_size;
    if (probe_size > PAGE_SIZE - p_in - sizeof(struct virtio_iommu_req_tail))
        TSKIP("PROBE request and response do not fit in one page");
    uint32_t endpoint;
    VV_TRY(iommu_blk_endpoint(&endpoint));
    uint32_t p_out = probe_size + sizeof(struct virtio_iommu_req_tail);
    uint8_t *buf = rig_alloc_pages(1);
    struct virtio_iommu_req_probe *p = (void *)buf;
    struct virtio_iommu_req_tail *p_tail = (void *)(buf + p_in + probe_size);
    struct virtio_iommu_req_attach *a = rig_alloc_pages(1);
    struct virtio_iommu_req_detach *d = rig_alloc_pages(1);

    p->head.type = VIRTIO_IOMMU_T_PROBE;
    p->endpoint = endpoint;
    p_tail->status = 0xFF;

    a->head.type = VIRTIO_IOMMU_T_ATTACH;
    a->domain = 7;
    a->endpoint = endpoint;
    a->tail.status = 0xFF;

    d->head.type = VIRTIO_IOMMU_T_DETACH;
    d->domain = 7;
    d->endpoint = endpoint;
    d->tail.status = 0xFF;

    uint64_t p_phys = rig_virt_to_phys(p);
    uint64_t a_phys = rig_virt_to_phys(a);
    uint64_t d_phys = rig_virt_to_phys(d);
    size_t a_in = (size_t)((uint8_t *)&a->tail - (uint8_t *)a);
    size_t d_in = (size_t)((uint8_t *)&d->tail - (uint8_t *)d);

    vring_raw_set_desc(vr, 0, p_phys, p_in, VRING_DESC_F_NEXT, 1);
    vring_raw_set_desc(vr, 1, p_phys + p_in, p_out,
                       VRING_DESC_F_WRITE, 0);
    vring_raw_set_desc(vr, 2, a_phys, a_in, VRING_DESC_F_NEXT, 3);
    vring_raw_set_desc(vr, 3, a_phys + a_in, sizeof(a->tail),
                       VRING_DESC_F_WRITE, 0);
    vring_raw_set_desc(vr, 4, d_phys, d_in, VRING_DESC_F_NEXT, 5);
    vring_raw_set_desc(vr, 5, d_phys + d_in, sizeof(d->tail),
                       VRING_DESC_F_WRITE, 0);

    vring_raw_set_avail(vr, 0, 0);
    vring_raw_set_avail(vr, 1, 2);
    vring_raw_set_avail(vr, 2, 4);
    vring_raw_set_avail_idx(vr, 3);

    VV_TRY(vv_kick_and_wait_n(dev, vr, 0, 3, VV_TIMEOUT_MS));
    if (p_tail->status != VIRTIO_IOMMU_S_OK ||
        a->tail.status != VIRTIO_IOMMU_S_OK ||
        d->tail.status != VIRTIO_IOMMU_S_OK)
        TFAIL("probe %u, attach %u, detach %u",
              p_tail->status, a->tail.status, d->tail.status);
    return TEST_PASS;
}

REGISTER_TEST_REQUIRES(I0070, VIRTIO_PCI_DEVICE_IOMMU,
              test_iommu_probe_before_attach,
              "Probe then attach then detach in one batch",
              VIRTIO_SPEC_V1_2, "5.13.5",
              VV_FEATURE_BIT(VIRTIO_IOMMU_F_PROBE), 0);
