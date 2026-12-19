# Virt Villain

Virt Villain tests virtual machine monitors and hypervisors from inside the guest. It boots a small Linux appliance under the VMM and drives virtual devices and hypervisor interfaces directly. Most tests send input that the specifications forbid and check that the host handles it without crashing, hanging or corrupting state.

The Virtio suite has found bugs in Cloud Hypervisor, QEMU and OpenVMM. They are listed under [Found bugs](docs/virtio/README.md#found-bugs).

## Test suites

| Suite | What it tests | VMMs |
| --- | --- | --- |
| [Virtio](docs/virtio/README.md) | Virtio devices, virtqueues and the PCI and MMIO transports | Cloud Hypervisor, QEMU and OpenVMM |
| [MSHV](docs/mshv/README.md) | The Linux MSHV interface for partitions and virtual processors under nested Hyper-V | Cloud Hypervisor and OpenVMM |
| [TLFS](docs/tlfs/README.md) | Hypervisor interfaces from the Hyper-V TLFS, provided by KVM or by Hyper-V itself | Cloud Hypervisor and OpenVMM |
| [Machine](docs/machine/README.md) | ACPI tables, PCI Express configuration space, ECAM and BARs of the emulated platform | Cloud Hypervisor, OpenVMM and QEMU |

## Quick start

This example runs on Linux with QEMU and access to `/dev/kvm`. The runner requires Python 3.11 or newer. The build requires a C compiler that can link static binaries. See [Virtio dependencies](docs/virtio/README.md#dependencies) for the full list.

```sh
make virtio
./run virtio --vmm /usr/bin/qemu-system-x86_64 B0001
```

The first run downloads a guest kernel. Omit the test ID to run all tests or add `-j 8` to run up to eight VMs in parallel. See [Test results](docs/test-results.md) for verdicts.

## Tools

Each tool takes the suite name as its first argument and works from any directory. Use `--help` before the suite name to list the suites or after it to list the suite options.

| Command | Purpose |
| --- | --- |
| `./run` | Run the tests of a suite |
| `./run-fuzz` | [Fuzz Virtio devices](docs/virtio/fuzzing.md) with generated virtqueue input |
| `./run-perf` | [Measure Virtio request performance](docs/virtio/performance.md) |
| `./build-kernel` | Build a guest kernel for the Virtio or MSHV suite |

## Building

`make` builds every suite that supports the compiler target and `make virtio`, `make mshv`, `make tlfs` or `make machine` builds one. Each suite builds into its own directory under `target`. Set `CC=musl-gcc` to build with musl. `make help` lists all targets, including the fuzzing and performance guests and the guest kernels.

## Reporting VMM bugs

If a test crashes or hangs a VMM or corrupts its memory, report it privately to that project as described in [SECURITY.md](SECURITY.md).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) to add tests or devices. It also covers the common library behind the suites and the commit rules.
