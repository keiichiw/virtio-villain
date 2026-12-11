/* SPDX-License-Identifier: Apache-2.0 */
/*
 * S0021: rapid_reset_cycle
 *
 * Perform DRIVER_OK -> reset -> DRIVER_OK in a very tight loop.
 * Tests device resilience to rapid lifecycle recycling where
 * internal state teardown and setup may overlap.
 */
#include "virtio/virtio_test.h"

static test_result_t test_rapid_reset_cycle(struct virtio_dev *dev)
{
    volatile struct virtio_pci_common_cfg *cfg = dev->common;

    /* Do 10 rapid reset cycles */
    for (int i = 0; i < 10; i++) {
        /* Reset */
        cfg->device_status = 0;
        __sync_synchronize();
        /* Don't wait for completion - immediately proceed */

        /* ACKNOWLEDGE then DRIVER (explicit writes avoid RMW race with reset) */
        cfg->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
        __sync_synchronize();
        cfg->device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER;
        __sync_synchronize();

        /* Accept offered word 0 and the base transport features. */
        cfg->device_feature_select = 0;
        __sync_synchronize();
        uint32_t feat = cfg->device_feature;
        cfg->driver_feature_select = 0;
        cfg->driver_feature = feat;
        cfg->driver_feature_select = 1;
        cfg->driver_feature = virtio_pci_base_features_hi(dev);
        __sync_synchronize();

        /* FEATURES_OK */
        cfg->device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                             VIRTIO_STATUS_FEATURES_OK;
        __sync_synchronize();

        /* DRIVER_OK */
        cfg->device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                             VIRTIO_STATUS_FEATURES_OK |
                             VIRTIO_STATUS_DRIVER_OK;
        __sync_synchronize();
    }

    /* Final cycle: actually do I/O to verify device is functional */
    virtio_pci_reset(dev);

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
    uint16_t qsize = virtio_pci_queue_size_clamp(dev, 0, 16);
    if (qsize == 0)
        TFAIL("queue 0 unavailable after reset");
    if (qsize < 3)
        return TEST_SKIP;

    struct vring tvr;
    vring_alloc(&tvr, qsize);
    vring_attach(dev, &tvr, 0);

    cfg->device_status |= VIRTIO_STATUS_DRIVER_OK;
    __sync_synchronize();

    struct virtio_blk_outhdr *hdr = blk_hdr(VIRTIO_BLK_T_IN, 0);
    uint8_t *data = rig_alloc_pages(1);
    uint8_t *status = rig_alloc_pages(1);

    *status = 0xFF;

    vv_desc(&tvr, 0, hdr, sizeof(*hdr), VRING_DESC_F_NEXT, 1);
    vv_desc(&tvr, 1, data, 512, VRING_DESC_F_NEXT | VRING_DESC_F_WRITE, 2);
    vv_desc(&tvr, 2, status, 1, VRING_DESC_F_WRITE, 0);

    vring_raw_set_avail(&tvr, 0, 0);
    vring_raw_set_avail_idx(&tvr, 1);

    return vv_kick_and_wait(dev, &tvr, 0, VV_TIMEOUT_MS);
}

REGISTER_TEST_DEV(S0021, VIRTIO_PCI_DEVICE_BLK, test_rapid_reset_cycle,
                  "Rapid DRIVER_OK -> reset -> DRIVER_OK cycling (10x)",
                  VIRTIO_SPEC_V1_2, "2.2");
