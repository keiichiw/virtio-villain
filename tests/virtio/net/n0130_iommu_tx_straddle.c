/* SPDX-License-Identifier: Apache-2.0 */
/*
 * N0130: A TX buffer spans adjacent IOVA mappings backed by disjoint
 * physical pages. Translating the entire buffer as one physical range
 * can fail and leave the device in NEEDS_RESET.
 *
 * A completion or graceful drop is acceptable. A mapped control checks
 * continued TX progress. An unmapped probe then verifies translation
 * through an IOMMU fault or NEEDS_RESET, without requiring one particular
 * device response to invalid DMA.
 */
#include "virtio/iommu_dma_helpers.h"
#include "virtio/net_tx_helpers.h"

#define TX_IOVA_BASE   0xA0000ULL
#define TX_BUF_OFFSET  0xB50ULL
#define TX_BUF_LEN     0x4D4U
#define TX_PROBE_IOVA  0xC0000ULL

enum tx_outcome { TX_WEDGED, TX_RETURNED, TX_NOPROGRESS };

static enum tx_outcome tx_submit_wait(struct virtio_dev *dev, struct vring *vr,
                                      uint64_t iova, uint32_t len)
{
    vring_raw_set_desc(vr, 0, iova, len, 0, 0);
    uint16_t before = vr->used->idx;
    __sync_synchronize();
    vring_submit(vr, 0);
    virtio_pci_kick(dev, vr->queue);

    for (int elapsed = 0; elapsed < VV_TIMEOUT_MS; elapsed += 10) {
        usleep(10000);
        __sync_synchronize();
        if (dev->common->device_status & VIRTIO_STATUS_NEEDS_RESET)
            return TX_WEDGED;
        if ((uint16_t)(vr->used->idx - before) >= 1) {
            usleep(50000);
            __sync_synchronize();
            if (dev->common->device_status & VIRTIO_STATUS_NEEDS_RESET)
                return TX_WEDGED;
            return TX_RETURNED;
        }
    }
    if (dev->common->device_status & VIRTIO_STATUS_NEEDS_RESET)
        return TX_WEDGED;
    return TX_NOPROGRESS;
}

static test_result_t translation_probe_result(struct iommu_dma *ctx,
                                               struct virtio_iommu_fault *fault,
                                               enum tx_outcome outcome)
{
    __sync_synchronize();
    if (ctx->events.used->idx != 0) {
        if (ctx->events.used->idx != 1 ||
            ctx->events.used->ring[0].id != 0 ||
            ctx->events.used->ring[0].len != sizeof(*fault))
            TFAIL("invalid IOMMU fault completion");
        if (fault->reason != VIRTIO_IOMMU_FAULT_R_MAPPING ||
            !(fault->flags & VIRTIO_IOMMU_FAULT_F_ADDRESS) ||
            fault->endpoint != ctx->endpoint ||
            fault->address != TX_PROBE_IOVA)
            TFAIL("IOMMU fault does not identify the unmapped TX probe");
        return TEST_PASS;
    }
    if (outcome == TX_WEDGED)
        return TEST_PASS;
    TREJECT("unmapped TX produced neither an IOMMU fault nor NEEDS_RESET");
}

static test_result_t check_tx_straddle(struct iommu_dma *ctx,
                                        struct virtio_dev *dev,
                                        struct vring *vr)
{
    if (!ctx->events.used)
        TSKIP("virtio-iommu has no event queue");
    if (virtio_pci_init_features(dev, 1ULL << VIRTIO_F_ACCESS_PLATFORM) < 0)
        TFAIL("could not renegotiate net with VIRTIO_F_ACCESS_PLATFORM");

    struct vring rxvr;
    vring_alloc(&rxvr, 16);
    VV_TRY(iommu_dma_attach(ctx));
    struct vring *rings[] = {&rxvr, vr};
    for (unsigned i = 0; i < sizeof(rings) / sizeof(rings[0]); i++) {
        VV_TRY(iommu_dma_identity(ctx, rings[i]->desc));
        VV_TRY(iommu_dma_identity(ctx, rings[i]->avail));
        VV_TRY(iommu_dma_identity(ctx, rings[i]->used));
    }

    uint8_t *page_a = rig_alloc_pages(1);
    (void)rig_alloc_pages(1);
    uint8_t *page_b = rig_alloc_pages(1);
    uint64_t phys_a = rig_virt_to_phys(page_a);
    uint64_t phys_b = rig_virt_to_phys(page_b);
    if (phys_a + PAGE_SIZE == phys_b || phys_b + PAGE_SIZE == phys_a)
        TSKIP("TX backing pages are physically contiguous");

    uint8_t *packet = net_tx_packet(0, TX_BUF_LEN - NET_TX_HEADER);
    uint32_t first = PAGE_SIZE - TX_BUF_OFFSET;
    memcpy(page_a + TX_BUF_OFFSET, packet, first);
    memcpy(page_b, packet + first, TX_BUF_LEN - first);
    uint8_t *control = net_tx_packet(1, 0x100 - NET_TX_HEADER);
    memcpy(page_a + 0x100, control, 0x100);

    VV_TRY(iommu_dma_map(ctx, TX_IOVA_BASE, phys_a,
                         VIRTIO_IOMMU_MAP_F_READ));
    VV_TRY(iommu_dma_map(ctx, TX_IOVA_BASE + PAGE_SIZE, phys_b,
                         VIRTIO_IOMMU_MAP_F_READ));

    struct virtio_iommu_fault *fault = rig_alloc_pages(1);
    vring_raw_set_desc(&ctx->events, 0, rig_virt_to_phys(fault),
                       sizeof(*fault), VRING_DESC_F_WRITE, 0);
    vring_submit(&ctx->events, 0);
    virtio_pci_kick(&ctx->iommu, ctx->events.queue);

    /* Install the mappings before enabling any translated queue access. */
    vring_attach(dev, &rxvr, 0);
    vring_attach(dev, vr, 1);
    dev->common->device_status |= VIRTIO_STATUS_DRIVER_OK;
    __sync_synchronize();

    uint64_t tx_iova = TX_IOVA_BASE + TX_BUF_OFFSET;
    enum tx_outcome outcome = tx_submit_wait(dev, vr, tx_iova, TX_BUF_LEN);
    if (outcome == TX_WEDGED)
        TWEDGED("net set NEEDS_RESET on a TX buffer straddling two IOMMU "
                "mappings (iova=0x%llx len=0x%x)",
                (unsigned long long)tx_iova, TX_BUF_LEN);
    if (outcome == TX_NOPROGRESS)
        TREJECT("net made no progress on the straddling TX buffer");

    outcome = tx_submit_wait(dev, vr, TX_IOVA_BASE + 0x100, 0x100);
    if (outcome == TX_WEDGED)
        TWEDGED("net set NEEDS_RESET on a mapped, non straddling TX buffer");
    if (outcome != TX_RETURNED)
        TREJECT("net made no progress on a mapped, non straddling TX buffer");
    if (ctx->events.used->idx != 0)
        TREJECT("IOMMU fault before the unmapped TX probe");

    outcome = tx_submit_wait(dev, vr, TX_PROBE_IOVA, 0x100);
    return translation_probe_result(ctx, fault, outcome);
}

static test_result_t test_net_iommu_tx_straddle(struct virtio_dev *dev,
                                                struct vring *vr)
{
    struct iommu_dma ctx;
    test_result_t result = iommu_dma_open(&ctx, dev);
    if (result == TEST_PASS)
        result = check_tx_straddle(&ctx, dev, vr);
    virtio_pci_reset(dev);
    return iommu_dma_close(&ctx, result);
}

REGISTER_TEST_Q_XFAIL(N0130, VIRTIO_PCI_DEVICE_NET, test_net_iommu_tx_straddle,
                "TX buffer straddling two IOMMU mappings wedges the device",
                VIRTIO_SPEC_V1_2, "5.1.6", 1);
