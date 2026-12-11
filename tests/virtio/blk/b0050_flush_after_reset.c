/* SPDX-License-Identifier: Apache-2.0 */
/*
 * B0050: blk_flush_after_reset
 *
 * Reset the device, reinitialize, then immediately issue a FLUSH.
 * Tests device handling of flush on a freshly initialized queue
 * with no prior writes to persist.
 */
#include "virtio/virtio_test.h"

static test_result_t test_blk_flush_after_reset(struct virtio_dev *dev)
{
    volatile struct virtio_pci_common_cfg *cfg = dev->common;

    /* Reset device */
    virtio_pci_reset(dev);

    /* Reinitialize */
    cfg->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
    __sync_synchronize();
    cfg->device_status |= VIRTIO_STATUS_DRIVER;
    __sync_synchronize();
    cfg->device_feature_select = 0;
    __sync_synchronize();
    uint32_t feat = cfg->device_feature;
    cfg->driver_feature_select = 0;
    cfg->driver_feature = feat;
    cfg->driver_feature_select = 1;
    cfg->driver_feature = virtio_pci_base_features_hi(dev);
    __sync_synchronize();
    cfg->device_status |= VIRTIO_STATUS_FEATURES_OK;
    __sync_synchronize();
    usleep(1000);
    if (!(cfg->device_status & VIRTIO_STATUS_FEATURES_OK))
        TREJECT("!(cfg->device_status & VIRTIO_STATUS_FEATURES_OK)");
    /* Set up queue */
    uint16_t qsize = virtio_pci_queue_size_clamp(dev, 0, 16);
    if (qsize == 0)
        TFAIL("queue 0 unavailable after reset");
    if (qsize < 2)
        return TEST_SKIP;

    struct vring tvr;
    vring_alloc(&tvr, qsize);
    vring_attach(dev, &tvr, 0);

    cfg->device_status |= VIRTIO_STATUS_DRIVER_OK;
    __sync_synchronize();

    /* Issue FLUSH immediately */
    struct virtio_blk_outhdr *hdr = blk_hdr(VIRTIO_BLK_T_FLUSH, 0);
    uint8_t *status = rig_alloc_pages(1);

    *status = 0xFF;

    vv_desc(&tvr, 0, hdr, sizeof(*hdr), VRING_DESC_F_NEXT, 1);
    vv_desc(&tvr, 1, status, 1, VRING_DESC_F_WRITE, 0);

    vring_raw_set_avail(&tvr, 0, 0);
    vring_raw_set_avail_idx(&tvr, 1);

    return vv_kick_and_wait(dev, &tvr, 0, VV_TIMEOUT_MS);
}

REGISTER_TEST_DEV(B0050, VIRTIO_PCI_DEVICE_BLK, test_blk_flush_after_reset,
                  "FLUSH immediately after device reset and reinit",
                  VIRTIO_SPEC_V1_2, "5.2.6.1");
