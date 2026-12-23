# Work package 2n.1 | Windows regression fixes

The native Windows 11 / MSVC 19.50 report concerns the 2m export based on
`1ecfeef60dcca629e634331f846980187d71034c` from
`codex/2c1-unc-smb-tests`. The corrected code and regression tests were
verified from the subsequent local worktree. This documentation commit
records their status. The corrected sources and tests remain local.

## Exclusive file installation

`execution_journal_tests` reported
`cannot protect installation directory from rename: Access is denied.`
The original directory handles allowed delete sharing. The executor
then called `ReOpenFile` with `FILE_READ_ATTRIBUTES`, sharing reads and
writes and omitting delete sharing. That reopen failed on the reported
host. An attributes-only handle also lacks the access needed to enforce
the intended share-mode exclusion.

The corrected Windows path requests `FILE_LIST_DIRECTORY |
FILE_READ_ATTRIBUTES` on the drive anchor and each directory, sharing
reads and writes while denying delete sharing. Descendants are opened
relative to checked handles. The executor compares the chain to the
approved identities, retains it through the rename and verification, and
uses the guarded parent handle for the exclusive installation. A
pre-existing incompatible delete handle blocks installation, and new
requests for delete access fail while the guard is held. Reparse-point
rejection and the atomic no-replacement rule remain in force.

The Windows regressions check a pre-existing delete handle, new delete
requests against the root and nested target parent during installation,
release of the guards and preservation of the installed staging identity.

## CLI approval metadata

`sync_cli_tests` reported
`Cannot complete command: current metadata differs from the preview scan`
at the first approved run with two new files. On Windows the scanner could
reuse size and last-write metadata cached during NTFS directory enumeration,
while approval queried those values from fresh handles. The original error
did not identify the differing field or path.

The corrected scanner queries the opened object without following a
reparse point and preserves the 100-ns resolution of Windows file times.
Approval still compares type, size and normalized last-write time exactly.
It now identifies the differing field and path. Object identities and
content hashes remain part of the approval evidence. The Windows
regression changes a fixture between enumeration and the scanner's
metadata read, checks the exact pre-1970 timestamp and correct size, and
confirms that approval rejects stale evidence and a later same-size
timestamp change.

`Writer::number<uint8_t>` now shifts a widened unsigned accumulator to
address MSVC warning C4333. The little-endian wire representation and
journal format are unchanged.

## Verification

| Environment | Debug | Release |
| --- | --- | --- |
| Linux x86-64, GCC | Build passed. CTest executed 7 suites, all passed. 11.33 s. | Build passed. CTest executed 7 suites, all passed. 3.78 s. |
| Windows x64 target, LLVM-MinGW | Build and test executable linking passed. CTest listed 8 suites. | Build and test executable linking passed. CTest listed 8 suites. |
| Native Windows 11 / MSVC 19.50 on local NTFS | Corrected build and CTest rerun pending. | Corrected build and CTest rerun pending. |
| Windows UNC/SMB integration | Corrected worktree not tested. | Corrected worktree not tested. |

The Linux runs executed `execution_journal_tests`,
`directory_scanner_tests`, `snapshot_tests`, `sync_preview_tests`,
`preview_cli_tests`, `sync_cli_tests` and `snapshot_store_tests`. The two
Windows CTest listings additionally included `snapshot_store_unc_tests`.
No Windows binaries were executed in the cross-build environments.

The native report establishes the two failures in the original export.
It does not establish a complete native pass count or configuration-by-
configuration results. Native Debug and Release must rerun the complete
CTest suites on local NTFS, including the new regressions and the first
CLI synchronization. Confirm that MSVC no longer issues C4333 and record
the separate read-only UNC/SMB result when a test share is available.
UNC/SMB writes remain out of scope.

## 2n.2 follow-up

Native standalone NTFS diagnostics reproduced the replacement failure
with the deny-delete target guard and demonstrated competing name changes
when delete sharing was enabled. The follow-up corrects the regression
assertion and records the remaining production limitation.
[2n.2 results and native verification instructions](../artifacts/2n.2/v1/summary.md)

## 2n.3 follow-up

The Windows target guard that prevents competing name changes also
blocks the application's own NTFS replacement. Both native MSVC
configurations were reported to return Win32 32. The dedicated refusal
regression was reported as passing. The 2n.3 review considered other
Windows APIs and kept the existing guard because no replacement with
equivalent target-name protection was demonstrated.
[2n.3 decision record and test status](../artifacts/2n.3/v1/summary.md)

## 2n.4 follow-up

The Windows production replacement remains blocked. The expanded analysis
covers rename APIs, oplocks, transactional NTFS and a managed target
namespace with a separate execution identity. No equivalent protection
was demonstrated for the current desktop model. This review did not
change implementation or test expectations and did not add native runs.
[2n.4 result and decision](../artifacts/2n.4/v1/summary.md)

## 2n.5 follow-up

The analysis separates oplock notifications from operations that wait
for acknowledgement and evaluates a transacted writer as a local NTFS
candidate. Two exclusive renames preserve collision detection but may
expose an absent target name between operations. The two-process
protocol and native MSVC instructions are available. No new native
Windows runtime results are available for this work package.
[2n.5 findings and verification status](../artifacts/2n.5/v1/summary.md)

## 2n.6 follow-up

The standalone diagnostic was published in commit `eeda22b`. It records
system-call outcomes, file identities, process barriers, oplock breaks and
acknowledgements, and visible namespace states of the two-rename sequence.
The syntax check ran without code generation. Native MSVC Debug and Release
builds and NTFS measurements remain pending. The diagnostic has no effect on
the production replacement path.
[2n.6 test status](../artifacts/2n.6/v1/summary.md)

The later reported Debug and Release TxF runs blocked a competing rename
and returned Win32 5 for the application rename. An open target handle
is the leading explanation. The disambiguating controls remain pending.
[TxF failure analysis](../artifacts/2n.6/v1/txf-failure-analysis.md)

## 2n.7 follow-up

The A/B/C TxF control uses identical fixtures and holds, closes, or omits
the transacted target handle. Concurrent access is excluded from this
control. Native Debug and Release build and runtime results are pending.
[2n.7 verification status](../artifacts/2n.7/v1/summary.md)

## Stage A conflict preservation (2p)

The Stage A path avoids Windows replacement of an existing name. A
verified incoming copy survives separately, while unresolved conflicts
retain the previous baseline. The same-content foreign-identity and
post-flush process-abort tests were cross-built. Native execution is
pending.
[Stage A test results](../artifacts/2p/v1/test-results.md)

## Stage A native verification (2p.1)

The available host is Linux on OverlayFS. Neither the native MSVC
Debug and Release builds nor the two NTFS acceptance cases have run.
The source manifest and the expected test log markers are recorded.
[2p.1 verification environment](../artifacts/2p.1/v1/environment.md)

## Stage A source integration (2p.3)

The Stage A source is integrated and matches the 2p.1 manifest.
Fresh Windows x64 cross-builds linked in Debug and Release. Both
native NTFS acceptance cases remain pending.
[2p.3 integration and verification](../artifacts/2p.3/v1/summary.md)

## Stage A native acceptance (2p.4)

The integrated source and all 29 manifest entries were verified. The
2p.4 host was Linux on OverlayFS. Native MSVC Debug and Release builds,
both NTFS acceptance cases and the complete local CTest runs are
pending. The launcher records each case separately and excludes the
UNC test.
[2p.4 status](../artifacts/2p.4/v1/summary.md) · [Windows procedure](../artifacts/2p.4/v1/windows-run.md)

## Stage A coordinator security (2p.4 v2)

The reported native Debug build succeeded. Test A stopped at the
coordinator security open with Win32 access denied. The local
correction opens the coordinator through its verified parent handle
and checks its identity before reading the owner and DACL. Both
configurations cross-built. The native security regression and
acceptance tests remain pending.
[2p.4 v2 verification](../artifacts/2p.4/v2/summary.md)
