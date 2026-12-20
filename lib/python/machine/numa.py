# SPDX-License-Identifier: Apache-2.0
"""NUMA layout that the ACPI0007 and PCIE0010 sidecars boot."""

BACKENDS = ("ch", "qemu", "openvmm")
DISTANCE = 30
# Node sizes differ, so swapped proximity domains show. They add up to the
# default guest memory.
SIZES = (320, 192)
HOTPLUG = 256


def domains(backend):
    """Proximity domains of the two nodes. Cloud Hypervisor accepts gaps."""
    return (0, 2) if backend == "ch" else (0, 1)


def parameters(backend):
    """Kernel parameters that describe the layout to the guest tests.

    machine.numa lists DOMAIN:CPU:MIB[:HOTPLUG_MIB] per node, machine.slit
    lists FROM.TO.DISTANCE and machine.pxm lists SEGMENT:BUS=DOMAIN for host
    bridges by the first bus that they decode.
    """
    first, second = domains(backend)
    hotplug = "" if backend == "openvmm" else f":{HOTPLUG}"
    nodes = f"{first}:0:{SIZES[0]},{second}:1:{SIZES[1]}{hotplug}"
    slit = f"{first}.{second}.{DISTANCE},{second}.{first}.{DISTANCE}"
    pxm = {"ch": f"0000:00={first},0001:00={second}", "qemu": f"0000:80={second}",
           "openvmm": f"0000:00={second}"}[backend]
    return f"machine.numa={nodes} machine.slit={slit} machine.pxm={pxm}"


def replace(command, option, value):
    command[command.index(option) + 1] = value


def launch(command, backend):
    first, second = domains(backend)
    if backend == "ch":
        replace(command, "--memory", "size=0,hotplug_method=virtio-mem")
        return command + [
            "--memory-zone", f"id=mem0,size={SIZES[0]}M",
            "--memory-zone", f"id=mem1,size={SIZES[1]}M,hotplug_size={HOTPLUG}M",
            "--numa", f"guest_numa_id={first},cpus=[0],distances=[{second}@{DISTANCE}],"
                      "memory_zones=mem0,pci_segments=[0]",
            "--numa", f"guest_numa_id={second},cpus=[1],distances=[{first}@{DISTANCE}],"
                      "memory_zones=mem1,pci_segments=[1]",
        ]
    if backend == "openvmm":
        index = command.index("-m")
        del command[index:index + 2]
        replace(command, "--pcie-root-complex", f"rc0,node={second}")
        return command + [
            "--numa", f"size={SIZES[0]}M,vps=[0]",
            "--numa", f"size={SIZES[1]}M,vps=[1]",
            "--numa-distance", f"{first}:{second}:{DISTANCE}",
            "--numa-distance", f"{second}:{first}:{DISTANCE}",
        ]
    total = sum(SIZES)
    replace(command, "-m", f"{total}M,slots=1,maxmem={total + HOTPLUG}M")
    return command + [
        "-object", f"memory-backend-ram,id=mem0,size={SIZES[0]}M",
        "-object", f"memory-backend-ram,id=mem1,size={SIZES[1]}M",
        "-numa", f"node,nodeid={first},cpus=0,memdev=mem0",
        "-numa", f"node,nodeid={second},cpus=1,memdev=mem1",
        "-numa", f"dist,src={first},dst={second},val={DISTANCE}",
        "-numa", f"dist,src={second},dst={first},val={DISTANCE}",
        # A second host bridge on bus 80h belongs to the second node.
        "-device", f"pxb-pcie,id=pxb1,bus_nr=128,numa_node={second},bus=pcie.0",
        "-device", "pcie-root-port,id=pxb_port,bus=pxb1,chassis=6",
        "-device", "virtio-rng-pci,bus=pxb_port",
    ]
