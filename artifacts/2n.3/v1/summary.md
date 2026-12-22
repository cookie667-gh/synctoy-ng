# 2n.3 v1 | Atomic replacement on Windows NTFS

**Status: production fix blocked.** No reviewed option was shown to
preserve the approved target-name binding through an atomic replacement
in the existing Windows desktop model. Production and test sources
were left unchanged. This work package changes documentation only.

Source reviewed on Linux x86-64 at local HEAD
`d52241ce57a4e00c50bb7b313af994fdb0bcf6fc`, with the existing uncommitted
2m through 2n.2 work on `codex/2c1-unc-smb-tests`. The published 2n.2
evidence is at `df899932d3acb8e2f8db3f11273f82143f7ff917`. The reviewed
`src/snapshot_store.cpp` has SHA-256
`e4773f7545109e7bb2ab1732110ba47158f41fa6857bebce8360e16be4cf8358`.

## Failure and required property

`ExecutionJournalSession::replace_file()` prepares the stage and an
independent, verified copy of the old contents, persists the intent,
and delegates to `perform_installation()`. The Windows code uses the
following handles through the critical phase. Opens through
`open_windows_relative()` also request `SYNCHRONIZE`.

| Object | Desired access | Sharing |
| --- | --- | --- |
| Directory chain | `FILE_LIST_DIRECTORY \| FILE_READ_ATTRIBUTES` | Read and write |
| Original target metadata | `FILE_READ_ATTRIBUTES` | Read, write and delete |
| Original target content | `FILE_READ_DATA \| FILE_READ_ATTRIBUTES` | Read and delete |
| Additional target guard, reopened from the checked target | `GENERIC_READ` | Read only |
| Replacement stage | `GENERIC_READ \| GENERIC_WRITE \| DELETE` | Read only |

After revalidation, `windows_rename()` submits the stage handle, the
guarded parent and a relative destination name to `NtSetInformationFile`
with `FileRenameInformationEx` (65) and the replace/POSIX flags (`0x03`).
The destination guard is still held. Historical native case C reproduced
`STATUS_SHARING_VIOLATION` (`0xc0000043`, Win32 32) after opening that
guard successfully. Case B allowed the application's rename and a
competitor to rebind the target name while holding the same original
object open. A protected parent handle guards the parent itself. It
does not make the destination directory entry immutable.
[2n.2 native evidence](https://github.com/cookie667-gh/synctoy-ng/blob/df899932d3acb8e2f8db3f11273f82143f7ff917/artifacts/2n.2/v1/logs/historical-ntfs-abc-excerpts.log)

## Alternatives reviewed

| Approach | Decision |
| --- | --- |
| `NtSetInformationFile` / `SetFileInformationByHandle` with rename information | The source is handle-bound, but the destination is a name. The request has no expected destination file ID. POSIX flags do not remove the observed conflict with the production guard. |
| `MoveFileExW` / `ReplaceFileW` | Both accept a target path without an expected ID. `ReplaceFileW` opens that path requesting `DELETE`, conflicting with the existing guard. Its documented partial failure states also require a separate recovery analysis. |
| `OpenFileById`, another file ID check, or a watcher | Identity-bound access to the original object does not pin the name through a subsequent rename. A post-check cannot prevent an overwrite that already took place. |
| Directory oplock | Microsoft documents that a break caused by changes to directory entries is advisory and does not wait for acknowledgement. The break behavior for renaming the directory itself does not protect its child names. No contract for an object oplock was established that both prevents competing target replacement and authorizes this stage-to-target rename while that protection remains active. |
| Two renames with a quarantine name, or in-place writes | Two renames expose an intermediate namespace state and require crash recovery across two operations. In-place writes do not provide an atomic old-or-new view. Both change the required semantics. |
| Transactional NTFS | Transactional isolation warrants a separate feasibility study if deployment explicitly requires it. Microsoft recommends alternatives because the APIs may be unavailable in future versions. No supported, natively verified TxF design with the required identity and recovery properties was established here. |

[Rename information and flags](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information)
[Win32 rename information](https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-file_rename_info)
[MoveFileExW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw)
[ReplaceFileW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-replacefilew)
[OpenFileById](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-openfilebyid)
[Directory oplock semantics](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_request_oplock)
[Microsoft TxF guidance](https://learn.microsoft.com/en-us/windows/win32/fileio/deprecation-of-txf)

A candidate outside the current model would be a pre-provisioned parent
namespace writable only by a separate execution identity. It would have
to exclude competing target and parent mutation rights, including
previously opened handles, and protect the ancestry. The same account
running multiple ordinary desktop processes is not such a boundary.
Inside a proven exclusive namespace, the executor could retain the
existing identity checks and independent backup, and the staged rename
could share delete access under that external protection. That design
would require a separate deployment contract and native proof before
any production use.

## Backup, recovery and release criteria

After the native refusal the current production path records an
uncertain attempt, retains the verified stage and backup, and does not
publish a new snapshot. Recovery still validates identities and content.
A confirmed retry against the unchanged original uses the same guarded
rename and can fail with the same code. A foreign target, even with the
same bytes, must remain untouched. No fallback was added.

Keep the existing A/B/C and refusal regressions. Add the following
native MSVC x64 Debug and Release checks when a candidate meets the
security requirement.

1. Complete a successful replacement and identify the installed object
   as the approved stage. Verify the original backup bytes and the
   journal before publishing the replacement snapshot.
2. Hold competing write/delete handles before protection is acquired.
   At a deterministic checkpoint after the last identity check, attempt
   a competing write, ordinary rename, deletion, POSIX replacement and
   parent substitution against isolated test fixtures. Require denial
   or refusal before any unrelated destination is overwritten.
3. Interrupt the run before and after the atomic operation and before
   snapshot publication. Validate backup and stage identities, reject
   substituted targets and modified or missing artifacts, and verify
   that recovery cannot bypass the protection required for normal runs.

## Verification

The native MSVC x64 Debug and Release production failures with Win32 32
and the dedicated NTFS regression pass are user-reported outcomes.
This session has no Windows/MSVC host and performed no new native
Windows or UNC/SMB run. The historic A/B/C logs are separate from the
current test runs.

| Environment | Debug | Release |
| --- | --- | --- |
| Linux x86-64, GCC 14.2.0 | CTest 7 passed, 0 failed, 0 skipped, 9.54 s | CTest 7 passed, 0 failed, 0 skipped, 4.06 s |
| Windows x64, LLVM-MinGW 23.1.8 on Linux | Build passed, CTest listed 9, executed 0 | Build passed, CTest listed 9, executed 0 |
| Native Windows MSVC x64 | Not run in this session | Not run in this session |

Linux ran `execution_journal_tests`, `directory_scanner_tests`,
`snapshot_tests`, `sync_preview_tests`, `preview_cli_tests`,
`sync_cli_tests` and `snapshot_store_tests`. The cross-builds
additionally listed `ntfs_replacement_regression_tests` and
`snapshot_store_unc_tests`. All build, Linux CTest and cross CTest
listing commands exited 0. No new compiler warnings were logged
during the incremental builds. MSVC diagnostics were not observed
in this session. The logs shorten the Cloud workspace paths. [Session logs](logs/)

CMake and CTest 3.25.2 reused the existing Linux caches
`../build-default` and `../build-release` and cross-caches
`../snapshot-store-windows-debug` and
`../snapshot-store-windows-release`. Commands were
`cmake --build <cache> --parallel 2` and
`ctest --test-dir <cache> --output-on-failure` for Linux or
`ctest --test-dir <cache> -N` for Windows cross-build registration.
