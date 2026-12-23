# Machine

The Machine suite tests the platform that a VMM emulates around its devices. It checks ACPI, PCI Express, SMBIOS, interrupt controllers, legacy PC devices and paravirtual devices against their public specifications, such as ACPI 6.6, the PCI Express Base Specification 6.4, the PCI Firmware Specification 3.3 and SMBIOS 3.10. It boots x86_64 and ARM64 guests on Cloud Hypervisor, OpenVMM and QEMU with KVM.

```sh
make machine
make machine-kernel
./run machine --vmm /path/to/cloud-hypervisor
./run machine --vmm /path/to/openvmm
./run machine --vmm /usr/bin/qemu-system-x86_64
./run machine --vmm /usr/bin/qemu-system-aarch64 --firmware /path/to/QEMU_EFI.fd
```

The runner identifies the VMM from the executable name. Without `--vmm` it uses `cloud-hypervisor` from `PATH`. Each test boots a fresh VM. On ARM64, QEMU needs UEFI firmware to provide ACPI even when the kernel and initramfs are passed directly. ARM64 guests boot with `acpi=on`, since Linux otherwise uses the device tree that a VMM passes along with ACPI. The runner looks for `/usr/share/qemu-efi-aarch64/QEMU_EFI.fd` and then `/usr/share/AAVMF/AAVMF_CODE.fd`. Use `--firmware` to override those paths.

## Kernel

`make machine-kernel` builds the profile in `kernel/machine`. `KERNEL_CONFIGS` adds config files and `KERNEL_ARGS` passes options to the [Rig kernel builder](../rig/kernel.md).

Use `--kernel` to select another kernel image for the host architecture, either x86_64 `bzImage` or ARM64 `Image`. It must meet these requirements.

- ACPI and PCI Express support with ECAM.
- `/dev/mem` with `CONFIG_STRICT_DEVMEM` disabled. Tests read tables and program BARs through it.
- x86_64 kernels need `CONFIG_X86_IOPL_IOPERM=y`. Tests write whole DWORDs to port CF8h, which `/dev/port` cannot do.
- `CONFIG_SERIAL_8250_PNP=y` for Cloud Hypervisor. Its hardware reduced ACPI platform provides the UART interrupt only through ACPI.
- The ACPICA debugger in debugfs with `CONFIG_ACPI_DEBUGGER_USER=y` and `CONFIG_ACPI_DEBUG=y`. Tests evaluate ACPI methods with chosen arguments through it.
- ACPI and native PCI hotplug, ACPI CPU hotplug, NUMA and the ACPI power button as an evdev input device for the tests with host actions.
- x86_64 kernels need `CONFIG_X86_PM_TIMER=y`. Without it an OpenVMM guest calibrates its clock against the PIT and may keep wrong time on a busy host.
- Memory hotplug and hot remove with `CONFIG_ACPI_HOTPLUG_MEMORY=y`.
- VFIO with `CONFIG_VFIO_NOIOMMU=y`. Tests receive the interrupts of a function through it.
- `CONFIG_VIRT_DRIVERS=y` and `CONFIG_VMGENID=y` for the VM Generation ID notification.
- ARM64 kernels need PL011 console support. x86_64 kernels use the 8250 console.
- No virtio or NVMe drivers, so the test functions stay unbound.

## VMM topologies

The runner adds PCI functions with MSI-X tables to each VM, so that BAR tests have functions to program. Disks are memory backed or small temporary files and need no images.

| VMM | Functions |
| --- | --- |
| Cloud Hypervisor | virtio-rng on segment 0, a virtio-blk disk on segment 1 and pvpanic |
| OpenVMM | virtio-blk, virtio-rng and NVMe behind three PCIe root ports and a fourth root port with ACPI hotplug and no device |
| QEMU | Q35 on x86_64 or `virt` on ARM64, with virtio-blk on the root complex and virtio-rng and NVMe behind two PCIe root ports |

On QEMU the virtio-rng function also loads a 2 KiB Expansion ROM that the runner writes into the test workspace. Tests with a sidecar may change this topology for their own VM.

## Host actions

Some tests need another topology or an action from the host, such as hot plug, a power button press or save and restore. They carry a Python sidecar beside their source with the same ID. A sidecar may add kernel parameters, change the VMM command line and run host actions through `ch-remote`, QMP or the OpenVMM console. The guest asks for an action with a `machine-host ACTION` console line and checks the effect itself, so verdicts still come only from the guest.

A test reports SKIP when its sidecar does not support the VMM or a host tool is missing. The runner looks for tools such as `ch-remote` and `qemu-img` next to the VMM executable and then in `PATH`. On OpenVMM the runner can press the power button, pause, resume and save and restore device state.

Tests that restart the guest use the power button as well. The sidecar presses it in every boot after the first, which tells the guest that it has been restarted.

## Running tests

| Prefix | Category | Sources |
| --- | --- | --- |
| ACPI | ACPI tables, fixed hardware and devices | [tests/machine/acpi](../../tests/machine/acpi) |
| FWCFG | QEMU firmware configuration device | [tests/machine/fwcfg](../../tests/machine/fwcfg) |
| IOAPIC | I/O APIC | [tests/machine/ioapic](../../tests/machine/ioapic) |
| LEGACY | PIC, PIT, RTC, UART, keyboard controller, ISA DMA and debug ports | [tests/machine/legacy](../../tests/machine/legacy) |
| PCIE | PCI Express configuration space, ECAM, BARs, link, power, reset, interrupts, errors and virtual functions | [tests/machine/pci](../../tests/machine/pci) |
| PL | Arm PrimeCell UART, clock and GPIO | [tests/machine/primecell](../../tests/machine/primecell) |
| PV | pvpanic and pvmemcontrol | [tests/machine/pv](../../tests/machine/pv) |
| SMBIOS | SMBIOS entry points and structures | [tests/machine/smbios](../../tests/machine/smbios) |

Use `./run machine --list` for all IDs and their specification references. Omitting IDs runs all tests. `-j N` runs N VMs in parallel and `-c` shows the console of one VM at a time.

BAR tests use driverless functions with an MSI-X table in a memory BAR. The guest writes the Message Data of table entry 0 through `/dev/mem` and reads it back to find where a BAR decodes. This needs no device protocol. A test reports SKIP when the VM offers no such function.

PV0002 needs a Cloud Hypervisor build with the `pvmemcontrol` feature and reports SKIP otherwise.

PCIE0064 reports [`WONTFIX`](../test-results.md) for a PCI segment that decodes bus 0 only and has a 1 MiB aligned ECAM base, as on Cloud Hypervisor.

A test fails when the VMM exits, the guest kernel panics or the deadline expires before the test reports its [verdict](../test-results.md). Reports and console logs are kept under `target/machine/appliance/results/TIMESTAMP-ID/` unless `--output` selects another new directory.

## Host checks

```sh
make selftest-machine
make lint-machine
```
