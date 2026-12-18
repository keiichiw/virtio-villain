# Virt Villain

Virt Villain combines the Virtio, MSHV and TLFS test suites with Rig. Rig provides shared guest libraries, host orchestration and kernel profiles.

## Entry points

The first argument selects a suite. Entry points work from any directory.

```sh
./run virtio --vmm /usr/bin/qemu-system-x86_64 B0001
./run-fuzz virtio fuzz --vmm /path/to/vmm
./run-perf virtio --vmm /path/to/vmm
./build-kernel mshv --source /path/to/linux
```

Use `--help` before a suite name to list available suites or after it for suite options.

## Build

`make` builds all suites with the system C compiler. Use `make virtio`, `make mshv` or `make tlfs` to build one suite. Each suite writes to its own directory under `target`. Set `CC=musl-gcc` to use musl.

`make virtio-fuzz` and `make virtio-perf` build the additional Virtio guests. `make virtio-kernel` and `make mshv-kernel MSHV_SOURCE=/path/to/linux` build guest kernels. `make selftest`, `make lint` and `make clean` apply to all components. `make help` lists the component targets.

## Components

- [Rig](docs/rig/README.md)
- [Virtio](docs/virtio/README.md)
- [MSHV](docs/mshv/README.md)
- [TLFS](docs/tlfs/README.md)
