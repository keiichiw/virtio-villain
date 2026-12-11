/* SPDX-License-Identifier: Apache-2.0 */
/*
 * S0020: feature_negotiation_all_bits_set
 *
 * Attempt to negotiate by accepting ALL 128 feature bits offered and
 * not-offered. The driver sets every bit in driver_feature. The device
 * must either accept only the bits it offered or reject FEATURES_OK.
 */
#include "virtio/virtio_test.h"

static test_result_t test_features_all_bits(struct virtio_dev *dev)
{
    volatile struct virtio_pci_common_cfg *cfg = dev->common;

    /* Reset device */
    virtio_pci_reset(dev);

    /* ACKNOWLEDGE then DRIVER */
    cfg->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
    __sync_synchronize();
    cfg->device_status |= VIRTIO_STATUS_DRIVER;
    __sync_synchronize();

    /* Set ALL feature bits (words 0-3) */
    for (uint32_t sel = 0; sel < 4; sel++) {
        cfg->driver_feature_select = sel;
        __sync_synchronize();
        cfg->driver_feature = 0xFFFFFFFF;
        __sync_synchronize();
    }

    /* FEATURES_OK */
    cfg->device_status |= VIRTIO_STATUS_FEATURES_OK;
    __sync_synchronize();
    usleep(10000);

    uint8_t status = cfg->device_status;
    if (!(status & VIRTIO_STATUS_FEATURES_OK)) {
        /* Device rejected FEATURES_OK - that's a valid response */
        TREJECT("!(status & VIRTIO_STATUS_FEATURES_OK)");
    }

    /* Set up a simple queue before DRIVER_OK and do a read */
    uint16_t qsize = virtio_pci_queue_size_clamp(dev, 0, 16);
    if (qsize == 0)
        TFAIL("queue 0 unavailable after reset");
    if (qsize < 3)
        return TEST_SKIP;

    struct vring tvr;
    vring_alloc(&tvr, qsize);
    vring_attach(dev, &tvr, 0);

    /* Device accepted - proceed to DRIVER_OK and do a simple I/O */
    cfg->device_status |= VIRTIO_STATUS_DRIVER_OK;
    __sync_synchronize();

    struct virtio_blk_outhdr *hdr = blk_hdr(VIRTIO_BLK_T_IN, 0);
    uint8_t *data = rig_alloc_pages(1);
    uint8_t *st = rig_alloc_pages(1);

    *st = 0xFF;

    uint64_t hdr_phys = rig_virt_to_phys(hdr);

    vring_raw_set_desc(&tvr, 0, hdr_phys, sizeof(*hdr), VRING_DESC_F_NEXT, 1);
    vv_desc(&tvr, 1, data, 512, VRING_DESC_F_NEXT | VRING_DESC_F_WRITE, 2);
    vv_desc(&tvr, 2, st, 1, VRING_DESC_F_WRITE, 0);

    vring_raw_set_avail(&tvr, 0, 0);
    vring_raw_set_avail_idx(&tvr, 1);

    return vv_kick_and_wait(dev, &tvr, 0, VV_TIMEOUT_MS);
}

REGISTER_TEST_DEV(S0020, VIRTIO_PCI_DEVICE_BLK, test_features_all_bits,
                  "Feature negotiation accepting all 128 bits",
                  VIRTIO_SPEC_V1_2, "2.2");
