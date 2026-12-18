# Repository guidance

These rules apply throughout the repository. See [the Rig documentation](docs/rig/README.md) for existing shared interfaces and suite layout.

## Documents

- Follow [CONTRIBUTING.md](CONTRIBUTING.md) for commit format, code style and adding tests or devices.
- Follow [SECURITY.md](SECURITY.md) when a test triggers a crash, panic or memory safety bug in a VMM. Report it privately to the security contact of that project. Do not file public issues that describe reproducers for unpatched VMM bugs. Treat a finding as sensitive when unsure.
- [CI](.github/workflows/selftest.yml) also builds with musl and for aarch64 and runs a UEFI smoke test. [.gitlint](.gitlint) checks commit messages.

## Ownership

- Rig owns reusable mechanisms independent of the protocol or device under test. Suites own protocol semantics, device fixtures, wire formats, feature selection, kernel policy and verdict interpretation.
- Keep shared runners VMM agnostic. Use existing Rig launch primitives for portable configuration. Keep test specific launch configuration and host actions in suite sidecars rather than adding test or VMM specific runner options.
- Shared protocol support belongs in a dedicated component rather than Rig. TLFS support must accommodate both KVM and MSHV. Both providers must execute meaningful shared tests. Provider management interfaces and unsupported operations remain explicit.
- Distinguish the hypervisor under test from the outer VMM. Running Hyper-V inside a KVM based VMM tests Hyper-V rather than the KVM TLFS implementation.
- Generic UEFI image construction, firmware preparation and launch mechanisms already belong to Rig. Reuse them. Share Hyper-V loader chains and ESP component policy outside Rig when multiple consumers need them. Do not duplicate generic boot support or move Hyper-V policy into Rig.

## Extraction boundaries

- Search existing Rig interfaces before adding helpers. Prefer adopting an existing mechanism over introducing another abstraction.
- Extract reusable fuzz campaign orchestration without moving suite input formats, mutations, seed policy or protocol specific fault interpretation.
- Extract reusable performance aggregation, comparison mechanics and latency sampling without moving suite report schemas, experiment policy or queue operations.
- Keep generic PCI capability traversal and platform resource discovery separate from protocol specific decoding and device matching. Shared discovery must validate its inputs rather than preserve fixed platform assumptions as a generic contract.
- Launch auxiliary processes such as daemons through `rig.process.spawn`, which stops them when its scope ends. Register their temporary files in the same cleanup scope. Daemon arguments, device selection and backing file policy remain suite owned.
- Prefer the smallest useful interface. Do not move whole modules merely because they contain some reusable code. Do not create speculative frameworks or abstractions for trivial single use helpers.

## Behavior preservation

- Preserve suite result contracts and expected failure policy. Do not normalize distinct suite semantics during extraction.
- Parse guest verdicts only from stdout. A shared VM batch is complete only after every expected test ID has a complete verdict line. Preserve completed verdicts when the remaining batch times out.
- Keep sidecar failures visible. Do not turn infrastructure failures or unsupported provider operations into successful results.
- Validate moved behavior with focused existing tests and relevant builds. Plain `make -j` must continue to work without compiler overrides.
- Update directly affected documentation when interfaces or usage change. Do not add internal extraction summaries or test status notes to user documentation.

## Validation

- Add tests for new or fixed behavior where possible. A bug fix needs a regression test that fails without the fix.
- Search existing selftests first. Extend an existing test rather than duplicating coverage.
- Run `make selftest` and `make lint` for every change, not only shared code.
- Run appliance tests when the change affects guest code, boot and launch, device fixtures or verdict handling. Test on at least one VMM the suite supports and preferably on all of them, since VMMs differ in memory layout, offered features and error handling. Virtio supports Cloud Hypervisor, QEMU and OpenVMM. MSHV supports Cloud Hypervisor and OpenVMM. Machine supports Cloud Hypervisor, OpenVMM and QEMU. Ask for VMM executables that are not on PATH. Ask before MSHV appliance runs, since a nested run can hang the host. Report which VMMs and runs were not possible.
- For Virtio, compare an unexpected verdict with QEMU, which implements the most devices and both transports. A failure on both VMMs points to the test and a failure on one points to VMM specific behavior. The specification decides which behavior is correct.
- Comparing verdicts with an unmodified build of the base commit separates regressions from preexisting failures and flaky tests.
