/* SPDX-License-Identifier: Apache-2.0 */
/*
 * D0035: ping then device reset then ping again.
 *
 * Submit a ping, reset the device, reinitialize, then ping again.
 * Tests that the watchdog correctly restarts its timer state after
 * a full device reset cycle.
 */
#include "virtio/virtio_test.h"

static test_result_t test_watchdog_reset_ping(struct virtio_dev *dev,
                                              struct vring *vr)
{
    /* First ping */
    uint8_t *buf1 = rig_alloc_pages(1);
    *buf1 = 0;
    vv_desc(vr, 0, buf1, 1, VRING_DESC_F_WRITE, 0);
    test_result_t r = vv_submit_and_wait(dev, vr, 0);
    if (r != TEST_PASS) return r;

    /* Reset */
    volatile struct virtio_pci_common_cfg *cfg = dev->common;
    virtio_pci_reset(dev);
    cfg->device_status = VIRTIO_STATUS_ACKNOWLEDGE;
    __sync_synchronize();
    cfg->device_status |= VIRTIO_STATUS_DRIVER;
    __sync_synchronize();
    cfg->device_feature_select = 0;
    __sync_synchronize();
    uint32_t f0 = cfg->device_feature;
    cfg->driver_feature_select = 0;
    cfg->driver_feature = f0;
    cfg->driver_feature_select = 1;
    cfg->driver_feature = virtio_pci_base_features_hi(dev);
    __sync_synchronize();
    cfg->device_status |= VIRTIO_STATUS_FEATURES_OK;
    __sync_synchronize();
    int features_ok = 0;
    for (int i = 0; i < 1000; i++) {
        usleep(1000);
        __sync_synchronize();
        if (cfg->device_status & VIRTIO_STATUS_FEATURES_OK) {
            features_ok = 1;
            break;
        }
    }
    if (!features_ok)
        TFAIL("feature negotiation rejected after reset");

    uint16_t qsize = virtio_pci_queue_size_clamp(dev, 0, 16);
    if (qsize == 0)
        TFAIL("queue 0 unavailable after reset");

    struct vring nv;
    vring_alloc(&nv, qsize);
    vring_attach(dev, &nv, 0);
    cfg->device_status |= VIRTIO_STATUS_DRIVER_OK;
    __sync_synchronize();

    /* Second ping after reset */
    uint8_t *buf2 = rig_alloc_pages(1);
    *buf2 = 0;
    vv_desc(&nv, 0, buf2, 1, VRING_DESC_F_WRITE, 0);
    vring_raw_set_avail(&nv, 0, 0);
    vring_raw_set_avail_idx(&nv, 1);

    return vv_kick_and_wait(dev, &nv, 0, VV_TIMEOUT_MS);
}

REGISTER_TEST(D0035, VIRTIO_PCI_DEVICE_WATCHDOG, test_watchdog_reset_ping,
              "Ping, reset device, reinit, ping again",
              VIRTIO_SPEC_V1_4, "-");
