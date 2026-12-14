/* SPDX-License-Identifier: Apache-2.0 */
/*
 * N0266: Cloud Hypervisor rejects omitted ACCESS_PLATFORM before
 * DRIVER_OK. Reset and complete a TX request with the feature accepted.
 * The sidecar selects the Cloud Hypervisor policy permitted by spec 6.2.
 */
#include "virtio/access_platform_helpers.h"
#include "virtio/net_tx_helpers.h"

static test_result_t check_frame(struct virtio_dev *dev, struct vring *tx,
                                  struct vv_host_sync *sync)
{
    return net_tx_frames(dev, tx, sync, "n0266", 1, 1, 60);
}

static test_result_t check_tx(struct virtio_dev *dev, struct vring *queues)
{
    if (dev->common->num_queues < 2)
        TFAIL("TX queue absent after reset");
    return net_rx_with_sync(dev, &queues[1], check_frame);
}

static test_result_t test_net_access_platform_rejected(struct virtio_dev *dev)
{
    return vv_check_access_platform_omission(dev, 1, check_tx);
}

REGISTER_TEST_DEV_REQUIRES(N0266, VIRTIO_PCI_DEVICE_NET,
                          test_net_access_platform_rejected,
                          "Required ACCESS_PLATFORM rejected then TX recovers",
                          VIRTIO_SPEC_V1_3, "2.2.2",
                          (1ULL << VIRTIO_F_ACCESS_PLATFORM), 2);
