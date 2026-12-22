# SPDX-License-Identifier: Apache-2.0
"""Place block and network endpoints behind virtio-iommu."""


def vmm_config():
    return {"opts": {"blk_iommu_platform": True, "net_iommu": True}}
