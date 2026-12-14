/* SPDX-License-Identifier: Apache-2.0 */
/*
 * S0097: Deliberately decline offered ACCESS_PLATFORM.
 *
 * Spec 6.1 recommends accepting ACCESS_PLATFORM. Section 6.2 allows
 * the device to refuse operation if the driver declines it. Reset,
 * accept the feature and require a successful read in either case.
 */
#include "virtio/access_platform_helpers.h"

static test_result_t test_access_platform_omitted(struct virtio_dev *dev)
{
    return vv_check_access_platform_omission(dev, 0,
                                             vv_access_platform_blk_read);
}

REGISTER_TEST_DEV_REQUIRES(S0097, VIRTIO_PCI_DEVICE_BLK,
                          test_access_platform_omitted,
                          "Decline ACCESS_PLATFORM then reset and recover",
                          VIRTIO_SPEC_V1_2, "6.2",
                          (1ULL << VIRTIO_F_ACCESS_PLATFORM), 0);
