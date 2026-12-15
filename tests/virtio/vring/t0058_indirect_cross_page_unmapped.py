# SPDX-License-Identifier: Apache-2.0
"""Keep the block device outside virtio-iommu so indirect descriptors remain available."""


def vmm_config():
    return {"opts": {"blk_iommu": False}}
