# SPDX-License-Identifier: Apache-2.0
"""SMBIOS0004 sidecar. Configures the system identity and passes it to the guest."""

import uuid

SUPPORTED_BACKENDS = ("ch", "qemu", "openvmm")
UUID = "12345678-9abc-def0-1234-56789abcdef0"
STRINGS = {
    "manufacturer": "Virt Villain #1",
    "product": "Machine (test) /x86\\arm",
    "version": "v1.0-rc+~!@$%^&*",
    # The longest string exceeds the 64 characters of SMBIOS before 2.3.
    "serial": "S" * 100 + "-end",
    "sku": "0",
    "family": "a  b",
}
OEM = ("first", "x" * 200, "io.systemd.credential:key;value")
CH_KEYS = {"manufacturer": "system_manufacturer", "product": "system_product_name",
           "version": "system_version", "serial": "system_serial_number",
           "sku": "system_sku_number", "family": "system_family"}


def kernel_parameters(backend):
    values = {name: text.encode() for name, text in STRINGS.items()}
    values["uuid"] = uuid.UUID(UUID).bytes_le
    if backend != "openvmm":
        values.update({f"oem{i}": text.encode() for i, text in enumerate(OEM, 1)})
    return " ".join(f"machine.{name}={value.hex()}" for name, value in values.items())


def launch(command, backend, workspace):
    if backend == "ch":
        fields = [f'{CH_KEYS[name]}="{text}"' for name, text in STRINGS.items()]
        platform = command.index("--platform") + 1
        command[platform] += "," + ",".join(
            [*fields, f"system_uuid={UUID}", "oem_strings=[" + ",".join(OEM) + "]"])
        return command
    fields = ",".join([*(f"{name}={text}" for name, text in STRINGS.items()), f"uuid={UUID}"])
    if backend == "openvmm":
        return command + ["--smbios", f"type=1,{fields}"]
    command += ["-smbios", f"type=1,{fields}"]
    return command + ["-smbios", "type=11," + ",".join(f"value={text}" for text in OEM)]
