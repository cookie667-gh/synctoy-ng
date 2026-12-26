# Snapshot store

Work package 2c.1 adds the read-only snapshot store. The public API is
declared in [snapshot_store.h](../include/synctoy/snapshot_store.h).

```cpp
explicit SnapshotStore(std::filesystem::path store_root);
std::optional<PairSnapshot> load_latest(const SyncPair& expected_pair) const;
```

A store directory belongs to one pair. Construction records its path. Loading
resolves relative paths against the current working directory. The store
filesystem and its permissions must support opening and inspecting the
directory chain.

## CURRENT v1

`CURRENT` is exactly 40 bytes. Integer fields use little-endian byte order.

| Offset | Width | Field |
| --- | --- | --- |
| 0 | 8 | ASCII magic `STNGCURR` |
| 8 | 4 | u32 format version, currently 1 |
| 12 | 16 | Nonzero pair ID in the order used by the snapshot codec |
| 28 | 8 | u64 generation, starting at 1 |
| 36 | 4 | CRC32C over bytes 0 through 35 |

The loader checks the marker against the expected pair ID and opens the file
named `snapshot-` followed by the generation as 20 zero-padded decimal digits
and `.bin`. For example, generation 1 uses
`snapshot-00000000000000000001.bin`. It checks the open file's size against the
64 MiB snapshot limit before allocating a buffer and reading. The
[snapshot codec](snapshot-format.md) validates the bytes, pair ID, ordered root
bindings and exact generation. A snapshot with a higher filename generation is
irrelevant to this lookup.

## Missing and invalid data

- A missing store directory or missing `CURRENT` returns `std::nullopt`.
  Only `CURRENT` establishes a published generation. The loader skips
  directory enumeration and ignores any generation files when the marker
  is absent.
- An invalid marker, a missing or invalid referenced snapshot, a mismatch
  with the expected pair, an oversize file, an unsupported store object or an
  I/O error raises `SnapshotFormatError`.

## Filesystem checks

The loader opens each directory component relative to an already opened
directory. Linux uses `openat` with `O_NOFOLLOW` and verifies file type and
size with `fstat`. Windows opens the drive or ordinary UNC share as an anchor,
then uses handle-relative opens and checks attributes on the resulting handles.
Symlinks and reparse points are rejected along the opened path. The file type,
size and reads refer to the same opened object. A short read or bytes past the
initial size are rejected. The CRC provides accidental-corruption detection.

Concurrent replacement may leave a reader using the previously opened
`CURRENT`. A coherent result requires the generation that marker names to
remain available. If it disappears during resolution, the loader raises
`SnapshotFormatError`. Generation publication, retention, recovery and
synchronization are subsequent work.

## Verification

The store tests cover uninitialized stores, marker validation, explicit
generation selection, missing or corrupt snapshots, file size limits,
binding mismatches and link rejection. The Linux tests also exercise a FIFO
in place of `CURRENT`. Native Windows verification is pending, including
the behavior on Windows reparse points and network shares.

The Windows suite creates NTFS directory Junctions with
`FSCTL_SET_REPARSE_POINT` and the mount-point tag. Fixture creation requires
ordinary write access to the temporary NTFS directory. It does not depend on
Developer Mode or the symbolic-link privilege. The cases put a Junction at
the store root, at `CURRENT`, and at the referenced snapshot filename. Each
case requires a reparse-point rejection. The suite reports an explicit skip
when the temporary volume lacks NTFS reparse-point support. On a suitable
volume, fixture creation errors fail the test and report the Windows error.

## Windows UNC/SMB integration test

Set `SYNCTOY_TEST_UNC_STORE_ROOT` to an existing, writable directory on a
real SMB share. For example, run the integration test from PowerShell
after building the Windows test binaries.

```powershell
$env:SYNCTOY_TEST_UNC_STORE_ROOT = '\\192.168.178.22\share'
ctest --test-dir build -C Debug -R '^snapshot_store_unc_tests$' --output-on-failure
```

Use `-C Release` for a Release build. An unset variable yields an explicit
CTest skip. A configured path that is invalid, unreachable, or unwritable
fails the test and reports the error. The test claims a unique
`synctoy-store-*` directory directly beneath the configured path and
uses the UNC path for all store access.

The test checks a missing store, an existing store with no `CURRENT`, a
valid marker and referenced snapshot, a marker with a damaged CRC, and a
valid marker whose snapshot file is missing. On success it removes the
fixture files and directories it created. On failure it leaves the
reported test directory for inspection if creation succeeded.

## Windows verification follow-up (2n.1)

The follow-up addresses the directory sharing guard used during execution and
the scan metadata used for approval. The verification record distinguishes
the original native failures from the corrected worktree's Linux tests,
Windows cross-builds and pending native reruns.
[2n.1 findings and verification status](windows-verification-2n.1.md)

## Konsolidierung 2026-12-26

Der Store wurde mit dem Journal-/Recovery-Stand aus dem Integrationsbranch
abgeglichen. Native MSVC Debug und Release Builds bestanden; die
`snapshot_store_tests` und `snapshot_store_unc_tests` bestanden in beiden
Konfigurationen. Der UNC/SMB-Test wurde tatsächlich ausgeführt. Historische
Resultate bleiben in den jeweiligen Work-Package-Berichten getrennt
ausgewiesen.
