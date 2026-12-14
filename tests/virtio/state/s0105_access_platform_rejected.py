# SPDX-License-Identifier: Apache-2.0
"""Exercise the Cloud Hypervisor policy for required ACCESS_PLATFORM."""

SUPPORTED_BACKENDS = ("ch",)


def vmm_config():
    return {"opts": {"blk_iommu": True}}
