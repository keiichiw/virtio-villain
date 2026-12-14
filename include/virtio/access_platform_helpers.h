/* SPDX-License-Identifier: Apache-2.0 */
#ifndef VV_ACCESS_PLATFORM_HELPERS_H
#define VV_ACCESS_PLATFORM_HELPERS_H

#include "virtio/host_sync.h"

static inline test_result_t vv_check_access_platform_omission(
    struct virtio_dev *dev, int require_rejection, test_fn check_io)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_F_ACCESS_PLATFORM))
        TSKIP("ACCESS_PLATFORM not offered");
    if (virtio_pci_init(dev) < 0)
        TFAIL("valid negotiation with ACCESS_PLATFORM failed");

    volatile struct virtio_pci_common_cfg *cfg = dev->common;
    uint32_t features = virtio_pci_base_features_hi(dev) &
                        ~(1u << (VIRTIO_F_ACCESS_PLATFORM - 32));
    virtio_pci_reset(dev);
    if (rig_mmio_read8(&cfg->device_status) != 0)
        TWEDGED("device reset did not complete");
    cfg->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
    __sync_synchronize();
    cfg->device_status |= VIRTIO_STATUS_DRIVER;
    for (unsigned word = 0; word < 4; word++) {
        rig_mmio_write32(&cfg->driver_feature_select, word);
        __sync_synchronize();
        rig_mmio_write32(&cfg->driver_feature, word == 1 ? features : 0);
    }
    const uint8_t base = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER;
    cfg->device_status = base | VIRTIO_STATUS_FEATURES_OK;
    __sync_synchronize();
    uint8_t status = rig_mmio_read8(&cfg->device_status);
    if ((status & ~VIRTIO_STATUS_FEATURES_OK) != base)
        TFAIL("unexpected status 0x%02x after declining ACCESS_PLATFORM", status);
    int rejected = !(status & VIRTIO_STATUS_FEATURES_OK);
    if (require_rejection && !rejected)
        TFAIL("FEATURES_OK accepted without required ACCESS_PLATFORM");

    if (virtio_pci_init(dev) < 0)
        TFAIL("negotiation with ACCESS_PLATFORM failed after reset");
    uint16_t count = cfg->num_queues;
    struct vring queues[16];
    if (count == 0 || count > sizeof(queues) / sizeof(queues[0]))
        TFAIL("cannot restore %u queues after reset", count);
    for (uint16_t queue = 0; queue < count; queue++) {
        cfg->queue_select = queue;
        __sync_synchronize();
        uint16_t size = cfg->queue_size;
        if (size < 4)
            TFAIL("queue %u has size %u after reset", queue, size);
        vring_alloc(&queues[queue], size < 16 ? size : 16);
        vring_attach(dev, &queues[queue], queue);
    }
    cfg->device_status |= VIRTIO_STATUS_DRIVER_OK;
    __sync_synchronize();
    VV_TRY(check_io(dev, queues));
    if (rejected && !require_rejection)
        TREJECT("device refused negotiation without ACCESS_PLATFORM and recovered");
    return TEST_PASS;
}

static inline test_result_t vv_access_platform_blk_read(struct virtio_dev *dev,
                                                         struct vring *queues)
{
    struct vv_host_sync sync = {0};
    VV_TRY(vv_host_sync_use(&sync, dev, NULL, &queues[0]));
    return vv_host_sync_read(&sync, 0);
}

#endif
