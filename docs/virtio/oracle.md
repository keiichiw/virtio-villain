# Userspace Oracle Runner

`make virtio-oracle` builds an optional host-side runner (`target/virtio/oracle`)
that runs unmodified Virtio suite C tests directly against `lean_virtio_oracle`
from [google/lean-virtio](https://github.com/google/lean-virtio) (or any
compatible oracle implementing the same line protocol) with **no VM boot, no
guest kernel, and no `/dev/kvm`**.

`lean_virtio_oracle` is a standalone binary compiled from a formal,
machine-checked OASIS VIRTIO 1.4 model. It communicates over a line-oriented
`stdin`/`stdout` pipe protocol, allowing `virt-villain` tests to run in
userspace in seconds both to validate formal device models and to cross-check
the tests themselves against strict specification rules.

| Aspect | VMM runner (`./run virtio -m <vmm>`) | Oracle runner (`./run virtio oracle` / `./target/virtio/oracle`) |
| --- | --- | --- |
| Execution environment | Boots Linux initramfs inside KVM/TCG VM | Native x86-64 Linux userspace process |
| Target under test | VMM binary (`cloud-hypervisor`, QEMU, OpenVMM) | `lean_virtio_oracle` (or compatible pipe oracle) |
| Device register path | Guest MMIO/BAR traps via hypervisor | `PROT_NONE` `mmap` + `SIGSEGV` decoder |
| Host sidecars & VFIO | Supported (QMP/`ch-remote`, VFIO MSI-X) | Not supported (`rig_irq_open` unavailable) |
| Invocation unit | Full suite or filter inside one VM | Supervised suite via `./run virtio oracle` or single test via `target/virtio/oracle` |

## Building

`virtio-oracle` is opt-in and does not affect `make`, `make virtio`, or guest
initramfs builds.

```bash
make virtio-oracle        # builds target/virtio/oracle (static x86-64 Linux ELF)
make clean-virtio-oracle  # removes target/virtio/oracle and its object directory
```

By default, `VIRTIO_ORACLE_CATEGORIES` compiles:

```text
vring packed pci mmio state rng console admin
```

Override `VIRTIO_ORACLE_CATEGORIES` on the `make` command line to build a
different subset:

```bash
make virtio-oracle VIRTIO_ORACLE_CATEGORIES="pci mmio"
```

## Usage

Build `lean_virtio_oracle` from
[google/lean-virtio](https://github.com/google/lean-virtio)
(`lake build lean_virtio_oracle`), then pass its path via `--oracle PATH` (which
takes precedence) or `LEAN_VIRTIO_ORACLE`.

### Managed Runner (`./run virtio oracle`)

Use `./run virtio oracle` to run tests with Rig process supervision, per-test
deadlines, parallel execution, progress output, and text/JSON/JUnit reporting:

```bash
export LEAN_VIRTIO_ORACLE=/path/to/lean-virtio/.lake/build/bin/lean_virtio_oracle

# List compiled tests
./run virtio oracle --list

# Run selected tests in parallel with a per-test deadline
./run virtio oracle -j 16 -t 10 PCI0001 T0001

# Run all compiled tests and emit a JSON report
./run virtio oracle -j 16 --format json --output oracle-results.json
```

### Direct C Runner (`./target/virtio/oracle`)

| Option | Effect |
| --- | --- |
| `--list`, `--list-tsv` | Print compiled tests as TSV (same 8-column schema as `target/virtio/init --list-tsv`). |
| `--oracle PATH` | Path to the oracle binary (overrides `LEAN_VIRTIO_ORACLE`). |
| `--singleport` | Omit `VIRTIO_CONSOLE_F_MULTIPORT` (offered by default on console tests). |
| `--no-emerg` | Omit `VIRTIO_CONSOLE_F_EMERG_WRITE` (offered by default on console tests). |
| `-h`, `--help` | Print CLI usage summary and exit. |

### Examples

```bash
export LEAN_VIRTIO_ORACLE=/path/to/lean-virtio/.lake/build/bin/lean_virtio_oracle

# Run individual tests directly
./target/virtio/oracle PCI0001
./target/virtio/oracle --oracle "$LEAN_VIRTIO_ORACLE" T0001

# Run negative-feature console tests (without MULTIPORT / EMERG_WRITE)
./run virtio oracle --singleport --no-emerg C0028 C0031
```

Example output:

```text
$ ./target/virtio/oracle PCI0001
[PASS] PCI0001

$ ./target/virtio/oracle T0001
vv-reject include/virtio/virtio_test.h:335: no device response within timeout
[REJECT] T0001
```

### Verdicts and Exit Codes

Each invocation runs one test in an isolated OS process and prints `[<VERDICT>]
<TEST>`:

| Verdict | Meaning |
| --- | --- |
| `PASS` / `REJECT` | Expected outcome: a valid operation completed or malformed input was rejected without wedging. |
| `SKIP` | Precondition not met in userspace (such as kernel VFIO MSI-X, legacy MSI, or SR-IOV). |
| `XFAIL` | Expected failure matched (`TEST_FLAG_XFAIL`). |
| `FAIL` / `WEDGED` / `XPASS` | Mismatch against strict specification rules (or an unexpected pass on an `XFAIL` test). |

Process exit codes:

- `0`: `PASS`, `REJECT`, `SKIP`, `XFAIL`, `--list`, `--list-tsv`, or `-h`/`--help`
- `1`: `FAIL`, `WEDGED`, `XPASS`, or oracle startup / pipe RPC failure
- `2`: Invalid CLI arguments or unknown test ID
- `99`: Unhandled x86-64 MMIO instruction encoding in the `SIGSEGV` decoder

## Limitations

- **x86-64 Linux only**: `x86_mmio_decode.c` decodes x86-64 machine instructions
  from Linux `ucontext_t` and rejects unsupported targets at compile time via
  `#if !defined(__x86_64__) || !defined(__linux__)`.
- **No kernel VFIO or host sidecars**: `rig_irq_open` returns
  `RIG_IRQ_UNAVAILABLE`, so tests gated purely on VFIO MSI-X interrupt
  observation skip cleanly. Tests that depend on external Python host sidecars
  run without host-side actions and may `SKIP`, `FAIL`, or time out depending on
  what each test checks.

## Architecture

```text
  +-----------------------------------+       +-------------------------------+
  | Test thread (unmodified C tests)  |------>| Shared anonymous guest RAM    |
  |  |  volatile BAR4 / MMIO v2 r/w   |       | [0x00010000, 0x20000000)      |
  |  v                                |       | + external mmap page table    |
  | PROT_NONE mmap + SIGSEGV handler  |       | (lib/virtio/oracle/memory.c)  |
  +-----------------------------------+       +-------------------------------+
     |  async-signal-safe SYS_futex RPC                      ^
     v                                                       |
  +-----------------------------------+                      |
  | Worker thread                     |<---------------------+
  | (mmio_bridge.c -> dev_client.c)   |
  +-----------------------------------+
     |  DEV_* line protocol over stdin/stdout pipes
     v
  +-----------------------------------+
  | lean_virtio_oracle (subprocess)   |
  +-----------------------------------+
```

### Why `PROT_NONE` + `SIGSEGV`?

Unmodified Virtio tests read and write device registers through raw `volatile` C
pointers (for example `dev->common->device_status = VIRTIO_STATUS_DRIVER;`).
Inside a VM, those accesses trap to the hypervisor via EPT/NPT. In userspace,
`mmio_bridge.c` allocates `PROT_NONE` anonymous mappings via `mmap(NULL, ...)`
for synthetic PCI BAR4, sibling BAR4, and MMIO v2 register windows, while
`pci_emu.c` exposes matching synthetic BAR/MMIO handles to the test library.
Every register read or write raises `SIGSEGV`; `x86_mmio_decode.c` decodes the
faulting instruction, performs the register transaction, updates `ucontext_t`,
and advances `RIP` without modifying `tests/virtio/` or `lib/virtio/`.

### Why a worker thread + `SYS_futex`?

A `SIGSEGV` handler may only call async-signal-safe functions, whereas speaking
to the oracle subprocess over pipes (formatting commands with `vsnprintf`,
bounded `poll()`/`write()`/`read()`), hex-encoding descriptor payloads, and
draining virtqueues uses `stdio` formatting and heap allocation.
When a register fault occurs, the signal handler parks the test thread on a
private `SYS_futex` word and wakes a dedicated worker thread to run the pipe RPC
and drain any kicked queues.

### Components

- `bin/virtio/oracle.c`: C entry point and CLI argument parsing, sharing test
  catalog listing, XFAIL remapping, and split/packed/MMIO dispatch with
  `bin/virtio/init.c` via `lib/virtio/dispatch.c`.
- `lib/python/virtio/oracle.py`: managed Python entry point (`./run virtio
  oracle`) reusing `rig.process`, `rig.results`, `rig.reporting`, and
  `rig.session` for supervision, deadlines, parallelism, and reporting.
- `lib/virtio/oracle/memory.c`: link-time alternative to `lib/rig/util.c`
  implementing the `include/rig/util.h` memory helpers with a shared anonymous
  guest RAM arena at `[0x00010000, 0x20000000)` plus page-level translation for
  direct test `mmap` allocations (with unmapped guard pages).
- `lib/virtio/oracle/pci_emu.c`: emulates 256-byte PCI configuration space
  (including `VIRTIO_PCI_CAP_PCI_CFG` and MSI-X Message Control), a per-process
  temporary sysfs `vendor`/`device` tree, and `rig_irq_*` stubs, reusing
  `lib/rig/pci_cap.c` for PCI capability traversal and MSI-X register helpers.
- `lib/virtio/oracle/x86_mmio_decode.{c,h}`: decodes faulting x86-64 loads,
  stores, RMW ALU operations, `xchg`, `cmovcc`, and bit tests from `ucontext_t`
  under `-O2`.
- `lib/virtio/oracle/mmio_bridge.c`: manages `PROT_NONE` mappings, `SIGSEGV`
  handling, and the futex RPC worker lifecycle.
- `lib/virtio/oracle/dev_client.c`: spawns the oracle subprocess with bounded
  `poll()` RPC deadlines and `SIGTERM`/`SIGKILL` teardown, validates `OK`
  replies and SG ranges explicitly, and translates register accesses, MSI-X
  updates, and queue kicks into the `DEV_*` pipe protocol.
