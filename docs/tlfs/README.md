# TLFS

The TLFS suite tests the [Hypervisor Top-Level Functional Specification 6.0b](https://github.com/MicrosoftDocs/Virtualization-Documentation/raw/live/tlfs/Hypervisor%20Top%20Level%20Functional%20Specification%20v6.0b.pdf) on x86_64. Both providers run the same guest probes against the synthetic MSRs, the hypercall interface, SynIC interrupts and synthetic timers. The MSHV provider also runs TL0001 through TL0020, which use Hyper-V parent management operations or MSHV interfaces.

```sh
make tlfs
make tlfs-kernel
./run tlfs --provider kvm --vmm /path/to/openvmm
./run tlfs --provider mshv --vmm /path/to/openvmm
```

KVM is the default provider. OpenVMM or Cloud Hypervisor boots a Linux appliance with nested virtualization. The appliance opens `/dev/kvm` and runs the probes in a child VM. Use `--kernel` to select an existing x86_64 `bzImage` with built in KVM, the appropriate CPU vendor driver and `CONFIG_KVM_HYPERV=y`. The supplied kernel profile also enables ACPI, PCI, x2APIC and KVM guest clock support for Cloud Hypervisor direct boot.

The MSHV provider uses [the nested Hyper-V boot inputs](../mshv/README.md#openvmm-with-kvm). In the OpenVMM configuration the outer VMM uses KVM, but Hyper-V is the target of the probes.

The MSHV provider shares the prepared kernel, ESP and OpenVMM firmware under `target/mshv` with the MSHV suite. `--build-dir` selects a different output root for both the shared inputs and the TLFS build. Use `--kernel`, `--esp` or `--firmware` for inputs prepared elsewhere.

Use `./run tlfs --list` to see all IDs and specification references. A test that requires the other provider reports `SKIP` without launching a VM for that test. A running guest also reports `SKIP` when CPUID does not advertise a required feature or recommend a required hypercall. If every selected test skips, the run exits with status 2 because it ran no assertions. See [Test results](../test-results.md) for all common verdicts.

TL0023 requires KVM CPUID enforcement. It checks that a guest can read the VP index MSR when advertised and receives `#GP` when the feature bit is clear.

Existing TL IDs are unchanged. Linux UAPI tests with ML and MR IDs remain in the [MSHV suite](../mshv/README.md). The shared guest OS ID MSR check does not replace the system identity CPUID assertion in TL0018.
