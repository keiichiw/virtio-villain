/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_SPEC_H
#define MACHINE_SPEC_H

#define MACHINE_ACPI_6_6 "ACPI-6.6"
#define MACHINE_PCIE_6_4 "PCIe-6.4"
#define MACHINE_PCI_FW_3_3 "PCIFW-3.3"
/* DMTF DSP0134 System Management BIOS Reference Specification 3.10.0 */
#define MACHINE_SMBIOS_3_10 "SMBIOS-3.10.0"
/* QEMU docs/specs/fw_cfg.rst and docs/specs/pvpanic.rst */
#define MACHINE_QEMU_FW_CFG "QEMU-fw_cfg"
#define MACHINE_QEMU_PVPANIC "QEMU-pvpanic"
/* Microsoft Virtual Machine Generation ID, August 1, 2012 */
#define MACHINE_VMGENID "VMGenID-2012"
/* Component datasheets that define the PC devices */
#define MACHINE_82093AA "Intel-82093AA"
#define MACHINE_8259A "Intel-8259A"
#define MACHINE_8254 "Intel-8254"
#define MACHINE_PC16550D "TI-PC16550D"
#define MACHINE_MC146818A "Motorola-MC146818A"
/* Arm PrimeCell technical reference manuals */
#define MACHINE_PL011 "Arm-DDI0183"
#define MACHINE_PL031 "Arm-DDI0224"
#define MACHINE_PL061 "Arm-DDI0190"
/* https://wiki.osdev.org for PC devices without a datasheet at hand */
#define MACHINE_OSDEV "OSDev"
/* Cloud Hypervisor documents and sources for devices without a specification */
#define MACHINE_CLOUD_HYPERVISOR "Cloud-Hypervisor"

#endif
