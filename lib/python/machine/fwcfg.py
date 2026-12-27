# SPDX-License-Identifier: Apache-2.0
"""The fw_cfg item that the FWCFG sidecars add to the VM."""

BACKENDS = ("ch", "qemu")
# include/machine/fwcfg.h defines the same item.
NAME = "opt/org.virt-villain/item"
TEXT = "virt-villain fw_cfg item 0123456789"


def launch(command, backend):
    if backend == "ch":
        return command + ["--fw-cfg-config", f"items=[name={NAME},string={TEXT}]"]
    return command + ["-fw_cfg", f"name={NAME},string={TEXT}"]
