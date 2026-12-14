/* SPDX-License-Identifier: Apache-2.0 */
/*
 * S0105: Cloud Hypervisor requires offered ACCESS_PLATFORM. Its refusal
 * must clear FEATURES_OK before DRIVER_OK under spec 2.2.2. Section 6.2
 * permits other devices to accept the omission, so the sidecar limits
 * this policy check to Cloud Hypervisor.
 */
#include "virtio/access_platform_helpers.h"

static test_result_t test_access_platform_rejected(struct virtio_dev *dev)
{
    return vv_check_access_platform_omission(dev, 1,
                                             vv_access_platform_blk_read);
}

REGISTER_TEST_DEV_REQUIRES(S0105, VIRTIO_PCI_DEVICE_BLK,
                          test_access_platform_rejected,
                          "Required ACCESS_PLATFORM rejected before DRIVER_OK",
                          VIRTIO_SPEC_V1_3, "2.2.2",
                          (1ULL << VIRTIO_F_ACCESS_PLATFORM), 0);
