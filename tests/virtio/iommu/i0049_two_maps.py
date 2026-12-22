# SPDX-License-Identifier: Apache-2.0
"""Place the block endpoint behind virtio-iommu."""


def vmm_config():
    return {"opts": {"blk_iommu_platform": True}}
