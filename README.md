# SyncToy NG

SyncToy NG is a C++20 synchronization project. The current CLI scans a
directory, and the core library can encode and validate paired snapshots.

## Build and test

```sh
cmake -S . -B build
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

The build requires CMake 3.25 or newer and a C++20 compiler.

## Project status

Work package 2n.1 addresses two failures reported on native Windows 11 with
MSVC 19.50. Linux Debug and Release passed all seven CTest suites for the
corrected worktree. Windows x64 Debug and Release cross-builds passed.
Native reruns on NTFS and the read-only UNC/SMB check remain pending.
The implementation and regression tests remain local to the corrected
worktree. [2n.1 findings and verification status](docs/windows-verification-2n.1.md)

Work package 2n.2 records the native NTFS replacement diagnosis and the
test assertion correction. Linux Debug and Release each passed seven
CTest suites. Windows x64 cross-builds passed in both configurations,
with nine suites listed and no Windows execution. The corrected test
still needs native MSVC verification. Windows replacement behavior
remains unchanged.
[2n.2 results and verification](artifacts/2n.2/v1/summary.md)

## Project documentation

At the close of each work package, update the README, the project status and
the affected technical documentation under `docs/`. Summarize the changes,
record which tests ran on Linux and native Windows, and list Windows
cross-build results separately. Document known limits and outstanding checks.

- Snapshot codec, binary format, validation rules, and the status of work package 2b. [Snapshot format v1](docs/snapshot-format.md)

## Work-package results

Each completed work package records its verification and relevant logs under `artifacts/<work-package>/<version>/`. The required format and publication rules are defined in [AGENTS.md](AGENTS.md) and [the results workflow](docs/results-workflow.md).
