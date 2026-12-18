# SPDX-License-Identifier: Apache-2.0
"""Prepared Hyper-V boot inputs and GRUB chainload policy."""

from dataclasses import dataclass
from rig.build import BuildContext
from rig.formats import validate_pe

ESP_COMPONENTS = {
    "EFI/BOOT/BOOTX64.EFI": "EFI/BOOT/bootx64.efi",
    "EFI/BOOT/grubx64.efi": "EFI/BOOT/grubx64.efi",
    "EFI/BOOT/mmx64.efi": "EFI/BOOT/mmx64.efi",
    "HvLoader.efi": "HvLoader.efi",
    "lxhvloader.dll": "lxhvloader.dll",
    "Windows/System32/hvix64.exe": "Windows/System32/hvix64.exe",
    "Windows/System32/hvax64.exe": "Windows/System32/hvax64.exe",
    "Windows/System32/kdstub.dll": "Windows/System32/kdstub.dll",
}


@dataclass(frozen=True)
class BootInputs:
    context: BuildContext

    @property
    def kernel_image(self):
        return self.context.kernel_image

    def esp(self, override):
        if override is not None:
            return override.resolve()
        path = self.context.target / "mshv-boot-inputs/esp"
        if not path.is_dir():
            raise RuntimeError(
                f"No prepared boot components at {path}. "
                "Run make mshv-esp with the matching TARGET or select --esp PATH.")
        return path.resolve()

    def openvmm_firmware(self, override):
        if override is not None:
            return override.resolve()
        path = self.context.target / "openvmm-firmware/MSVM.fd"
        if not path.is_file():
            raise RuntimeError(
                f"No prepared OpenVMM firmware at {path}. "
                "Run make mshv-firmware with the matching TARGET or select --firmware PATH.")
        return path.resolve()


def files(esp):
    return {name: esp / source for name, source in ESP_COMPONENTS.items()}


def checks(esp):
    return [("x86-64 PE/COFF boot component", esp / name, validate_pe)
            for name in ESP_COMPONENTS.values()]


def chainload(prefix):
    return (
        "  search --no-floppy --set=root --file /HvLoader.efi\n"
        "  if chainloader /HvLoader.efi lxhvloader.dll "
        r"MSHV_ROOT=\\Windows MSHV_ENABLE=TRUE MSHV_SCHEDULER_TYPE=ROOT "
        "MSHV_X2APIC_POLICY=ENABLE "
        "MSHV_LOAD_OPTION=INCLUDETRACEMETADATA=1 MSHV_FORCE_NESTED=TRUE; then\n"
        "    if boot; then\n"
        f"      echo {prefix}-hyperv-loader-success\n"
        "    else\n"
        f"      echo {prefix}-error hyper-v-loader\n"
        "      halt\n"
        "    fi\n"
        "  else\n"
        f"    echo {prefix}-error chainloader\n"
        "    halt\n"
        "  fi\n"
        f"  echo {prefix}-hyperv-returned\n"
    )
