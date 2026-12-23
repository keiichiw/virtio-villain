# SPDX-License-Identifier: Apache-2.0
"""ACPI0028 sidecar. Boots two nodes with known latency and bandwidth on QEMU."""

SUPPORTED_BACKENDS = ("qemu",)
SIZE = 256
CACHE = 16384
# Nanoseconds and MB/s from the processors in node 0 to each node. The values
# of one kind have no large common factor.
LATENCY = {0: 7, 1: 65}
BANDWIDTH = {0: 30001, 1: 9973}
ACCESS_LATENCY, ACCESS_BANDWIDTH = 0, 3


def kernel_parameters(backend):
    values = [f"0.{node}.{ACCESS_LATENCY}.{value * 1000}" for node, value in LATENCY.items()]
    values += [f"0.{node}.{ACCESS_BANDWIDTH}.{value}" for node, value in BANDWIDTH.items()]
    return f"machine.hmat={','.join(values)} machine.hmat_cache={CACHE}"


def launch(command, backend, workspace):
    command[command.index("-M") + 1] += ",hmat=on"
    command[command.index("-m") + 1] = f"{2 * SIZE}M"
    command += [
        "-object", f"memory-backend-ram,id=near,size={SIZE}M",
        "-object", f"memory-backend-ram,id=far,size={SIZE}M",
        "-numa", "node,nodeid=0,cpus=0-1,memdev=near",
        "-numa", "node,nodeid=1,memdev=far,initiator=0",
    ]
    for node in LATENCY:
        locality = f"hmat-lb,initiator=0,target={node},hierarchy=memory"
        command += [
            "-numa", f"{locality},data-type=access-latency,latency={LATENCY[node]}",
            "-numa", f"{locality},data-type=access-bandwidth,bandwidth={BANDWIDTH[node]}M",
        ]
    return command + ["-numa", f"hmat-cache,node-id=1,size={CACHE},level=1,"
                               "associativity=direct,policy=write-back,line=64"]
