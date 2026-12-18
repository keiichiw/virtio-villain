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

The Virtio suite is the easiest one to try. It needs a Linux host with access to `/dev/kvm`, Python 3.11 or newer and a VMM. QEMU from your distribution is enough to start. The build also needs a C compiler that can link static binaries. [Dependencies](docs/virtio/README.md#dependencies) lists everything.

```sh
make virtio
./run virtio --vmm /usr/bin/qemu-system-x86_64 B0001
```

The first run downloads a guest kernel. Each test prints a verdict. PASS and REJECT are acceptable outcomes. [Test results](docs/virtio/README.md#test-results) explains all verdicts. Omit the test ID to run all tests and add `-j 8` to run eight VMs in parallel.

## Tools

Each tool takes the suite name as its first argument and works from any directory. Use `--help` before the suite name to list the suites or after it to list the suite options.

| Command | Purpose |
| --- | --- |
| `./run` | Run the tests of a suite |
| `./run-fuzz` | [Fuzz Virtio devices](docs/virtio/fuzzing.md) with generated virtqueue input |
| `./run-perf` | [Measure Virtio request performance](docs/virtio/performance.md) |
| `./build-kernel` | Build a guest kernel for the Virtio or MSHV suite |

## Building

`make` builds all suites and `make virtio`, `make mshv`, `make tlfs` or `make machine` builds one. Each suite builds into its own directory under `target`. Set `CC=musl-gcc` to build with musl. `make help` lists all targets, including the fuzzing and performance guests and the guest kernels.

## Reporting VMM bugs

If a test crashes or hangs a VMM or corrupts its memory, report it privately to that project as described in [SECURITY.md](SECURITY.md).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) to add tests or devices. It also covers the common library behind the suites and the commit rules.
