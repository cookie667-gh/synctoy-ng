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

Work package 2n.3 reviewed the remaining atomic replacement failure on
Windows NTFS. The reported MSVC Debug and Release runs still return
Win32 32 for production replacement. The dedicated refusal regression
was reported as passing. The current backend has no verified way to
replace a file atomically while retaining its target-name protection.
[2n.3 decision record and test status](artifacts/2n.3/v1/summary.md)

Work package 2n.4 evaluated alternative Windows rename APIs and protection
models. Production replacement remains blocked in the current desktop
model. An exclusively managed local NTFS target would require a separate
execution identity and native verification before enabling replacement.
[2n.4 decision and verification status](artifacts/2n.4/v1/summary.md)

Work package 2n.5 specifies native probes for oplock acknowledgements
and a Transactional NTFS writer. It also examines a pair of exclusive
renames. That approach leaves an interval in which the target name is
absent. Native validation is pending and production replacement
remains blocked.
[2n.5 analysis and native test matrix](artifacts/2n.5/v1/summary.md)

## Project documentation

At the close of each work package, update the README, the project status and
the affected technical documentation under `docs/`. Summarize the changes,
record which tests ran on Linux and native Windows, and list Windows
cross-build results separately. Document known limits and outstanding checks.

- Snapshot codec, binary format, validation rules, and the status of work package 2b. [Snapshot format v1](docs/snapshot-format.md)

## Work-package results

Each completed work package records its verification and relevant logs under `artifacts/<work-package>/<version>/`. The required format and publication rules are defined in [AGENTS.md](AGENTS.md) and [the results workflow](docs/results-workflow.md).

## Windows NTFS lock diagnostic (2n.6)

The standalone diagnostic exercises Transactional NTFS, file and directory
oplocks, and the two-step exchange using separate processes and synthetic
fixtures. Native MSVC x64 builds and local NTFS execution are pending.
[2n.6 status and test design](artifacts/2n.6/v1/summary.md)

In the reported native TxF run a competing rename was blocked, while
the application rename failed before commit. The suspected cause and
pending native controls are recorded separately.
[TxF failure analysis](artifacts/2n.6/v1/txf-failure-analysis.md)

## Synchronization strategy research (2o)

The comparison of FreeFileSync, rsync and SyncToy 2.1 proposes preserving
conflicting versions while keeping the existing destination name intact.
[2o findings and implementation plan](artifacts/2o-sync-strategy-research/v1/summary.md)

## TxF target-handle control (2n.7)

The standalone A/B/C control isolates whether an open transacted target
handle explains Win32 error 5. Static syntax checking completed. Native
MSVC x64 builds and local NTFS measurements remain pending.
[2n.7 control and verification status](artifacts/2n.7/v1/summary.md)

## NTFS conflict preservation (2p)

Stage A preserves the approved incoming version in a protected local
coordinator and leaves the existing NTFS target untouched. The
implementation is integrated on the work branch. The integrated source
passed Linux tests and cross-built for Windows x64. Native acceptance
remains pending.
[Stage A status](artifacts/2p/v1/summary.md)

The separate 2p.1 native verification remains blocked by the lack of
a reachable Windows/MSVC x64 test host with the Stage A source state.
[2p.1 verification status](artifacts/2p.1/v1/summary.md)

The 2p.3 report records the restored source baseline, verified patch
application and fresh build and test results.
[Stage A integration report](artifacts/2p.3/v1/summary.md)

The 2p.4 acceptance procedure records the verified source inputs and
provides a native Windows launcher. Debug, Release and both local NTFS
acceptance cases still require execution on Windows.
[2p.4 Windows acceptance](artifacts/2p.4/v1/summary.md)

The 2p.4 v2 report records the native coordinator access failure and
the local handle-relative correction. Native MSVC builds and both
NTFS acceptance cases for that correction remain pending.
[2p.4 v2 verification](artifacts/2p.4/v2/summary.md)
