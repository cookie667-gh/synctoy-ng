# 2n.2 v1 | NTFS replacement regression results

Recorded on 2026-12-22 UTC. The tested Cloud worktree was based on
`d52241ce57a4e00c50bb7b313af994fdb0bcf6fc` with uncommitted 2m, 2n.1 and
2n.2 changes. The publication baseline is
`10479483140470420a768947c8a877d641376475` on
`codex/2c1-unc-smb-tests`. The two text patches in
[transfer/](transfer/) carry only CMake test registration and test
changes. This result publication does not install them in the source
tree.

## Result and production decision

The test catches the original `std::system_error` by reference. It
asserts Win32 `ERROR_SHARING_VIOLATION` (32) and the operation prefix
`cannot atomically replace approved file:` separately. Returning a base
exception by value previously discarded the operation prefix provided
by the derived error. The updated assertion preserves the subsequent
original, backup, journal, snapshot and recovery checks.

The historical standalone native measurements isolate the failure at
`NtSetInformationFile(FileRenameInformationEx)`. Case C opened the
`FILE_SHARE_READ` target guard successfully, then returned
`STATUS_SHARING_VIOLATION` (`0xC0000043`, Win32 32) at the rename. Cases A
and B replaced the file. B, with `FILE_SHARE_DELETE`, also allowed a
competing rename, deletion and POSIX replacement while the guard was
held. The backup remained intact in all 18 historical trials.
[Historical NTFS excerpts](logs/historical-ntfs-abc-excerpts.log)

`replace_file()` still holds the deny-DELETE target guard across the
rename. This is the failing configuration from the historical
comparison. The production rename request names a destination relative
to the protected parent. It has no argument for the expected identity
of the destination entry. An open file handle preserves object
identity, but with delete sharing it does not preserve the mapping of
the destination name. A final ID check before the rename would still
leave a race, and a check afterward would only detect a completed
overwrite. `ReplaceFileW` is also path-based and has no expected-target
identity parameter. An oplock break notification is insufficient
without proof that the required namespace protection spans the rename,
including the application's own rename and competing POSIX operations.
[FILE_RENAME_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information)
[ReplaceFileW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-replacefilew)
[Oplock request](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_request_oplock)

No equivalent protection was established for the current Windows
design, including recovery. Production code was left untouched. A
future backend would need an atomic operation conditional on the
target identity or a separately enforced exclusive namespace.
Specifically, enabling delete sharing by itself is unsafe. The current
production failure in Windows replacement and the affected
`execution_journal_tests` and `sync_cli_tests` success paths remains open.
The existing refusal keeps the journal and recovery artifacts and
does not publish the failed run as a new snapshot.

## Current verification

Host Linux 6.18.64 x86-64, GCC 14.2.0 for Linux, LLVM-MinGW Clang
23.1.8 for Windows x64, CMake and CTest 3.25.2. Paths in the logs were
shortened for publication.

| Environment | Debug | Release |
| --- | --- | --- |
| Linux native | Configure/build exit 0. CTest exit 0, 7 passed, 0 failed, 0 skipped, 10.56 s. | Configure/build exit 0. CTest exit 0, 7 passed, 0 failed, 0 skipped, 3.76 s. |
| Windows x64 cross-build | Configure/build exit 0. CTest list mode exit 0, 9 listed, 0 executed. | Configure/build exit 0. CTest list mode exit 0, 9 listed, 0 executed. |
| Native Windows/MSVC/NTFS, corrected test | Not run. No Windows host in the Cloud session. | Not run. No Windows host in the Cloud session. |
| Native Windows UNC/SMB | Not run. No Windows host or native test share used. | Not run. No Windows host or native test share used. |

Linux passed `execution_journal_tests`, `directory_scanner_tests`,
`snapshot_tests`, `sync_preview_tests`, `preview_cli_tests`,
`sync_cli_tests` and `snapshot_store_tests` in both configurations.
Windows additionally listed `ntfs_replacement_regression_tests` and
`snapshot_store_unc_tests`. The Windows-only assertion was cross-built,
but its runtime behavior was not verified by the Linux tests.
Linux emitted the existing CMake CMP0054 developer warning in
`sync_cli_tests.cmake`. MSVC warning C4333 was not rechecked natively.
[Rerun logs](logs/)

From the repository root, the rerun configured with
`cmake -S . -B <cache> -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=<config>`,
built with `cmake --build <cache> --parallel 2` and used
`ctest --test-dir <cache> --verbose --output-on-failure` for Linux or
`ctest --test-dir <cache> -N` for cross-build registration. The reused
caches were `../build-default`, `../build-release`,
`../snapshot-store-windows-debug` and
`../snapshot-store-windows-release`. The cross-caches already selected
the LLVM-MinGW x64 compiler and `CMAKE_SYSTEM_NAME=Windows`.
The tested assertion file has SHA-256
`504a79c273d56bf390699e46230b687483e203dc4d62bc684a6bdc523b4f53b6`.

Next required check is the [native MSVC x64 verification](windows-verification.md)
with the corrected test in Debug and Release.
