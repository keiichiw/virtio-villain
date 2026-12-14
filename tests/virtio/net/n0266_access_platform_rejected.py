# SPDX-License-Identifier: Apache-2.0
"""Place the net device behind the Cloud Hypervisor virtio IOMMU."""

from virtio.net_lifecycle import RxPeer, tx_frame

SUPPORTED_BACKENDS = ("ch",)
peer = RxPeer()


def vmm_config():
    config = peer.configure()
    config["opts"]["net_iommu"] = True
    return config


def run(ctx):
    peer.expect_tx(ctx, "n0266", [tx_frame(1, 60)])
