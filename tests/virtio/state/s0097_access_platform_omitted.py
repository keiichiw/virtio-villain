# SPDX-License-Identifier: Apache-2.0
"""Offer ACCESS_PLATFORM on QEMU as well as the default CH block fixture."""


def vmm_config():
    return {"opts": {"blk_iommu_platform": True}}
