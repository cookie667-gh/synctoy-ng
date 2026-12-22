# Stage A · Implementation

This is a local NTFS conflict-preservation path for an already approved
regular-file replacement. Windows proposals that would otherwise replace
an existing target are presented as `[CONFLICT COPY]`. If a preview is
executable and contains replacements, one run approves only the first
replacement as a conflict copy. Other proposals remain pending. Preview
conflicts and incomplete scans remain blocked. The Linux exchange path
and the UNC/SMB read-only boundary remain in place.

## Storage and commit order

- The coordinator must be on local NTFS outside both roots. Its existing
  directory must be owned by the current user. Effective grant entries
  that permit another principal to change names, data or access control
  are refused. SYSTEM and local administrators are trusted. Exotic access
  entries are refused. The existing coordinator locks, checked
  directory handles and a separate private, exclusive file creation
  are used. The coordinator is deployment-provisioned. This does
  not isolate programs running with the same user identity.
- The journal records a reservation before creation. Pair, run ID and
  the sole approved action (index 0), relative path, original
  identity and the expected source size and SHA-256 come from the
  embedded approval. The source is re-opened and verified by identity,
  type and contents. Only simple, single-link, non-encrypted NTFS files
  with the default data stream are copied.
- The read-only target observation distinguishes a foreign identity
  before any content classification, changed bytes of the approved
  object, a missing name, inaccessible data, an ambiguous path and
  the case of unavailable identity-safe replacement. Observed identity
  and any Win32 error are preserved. Observation describes the moment
  of the check. It cannot grant an overwrite.
- The new file is created by a handle-relative exclusive open. After
  creation its identity is recorded, bytes are copied from the approved
  source handle, and size and SHA-256 are checked against the embedded
  approval. `FlushFileBuffers` and name/identity verification precede
  the durable `stage_ready` receipt. A separate `secured` receipt
  ends copying. There are also `reserved`, `created` and `failed`
  states. A Win32 copy error is separate from target observation errors.
  A partial or unverified file never gets a secured receipt.
- No target write, backup move or unlink is issued. A displaced
  original cannot be reconstructed if it was removed externally
  and no earlier verified backup exists. There is no automatic
  collision retry, cleanup or target resolution.

## Recovery and compatibility

Recovery reopens the exact coordinator artifact, checks its recorded file
identity, verifies regular type, link count, default data stream, size
and SHA-256. It also checks the previous snapshot generation and digest.
A complete artifact at `created` can be flushed again before recording
`stage_ready`. An explicit `recover --resume` confirmation records
`secured` with recovery provenance. A byte-identical file with a new ID
cannot be used. An unowned reservation, failed copy, changed or absent
artifact or changed baseline remains blocked. No inferred ownership or
deletion is based on a name alone.

An unresolved conflict keeps the journal active and blocks further
runs through the same coordinator. The first implementation provides
inspection and recovery of the copy, with manual resolution required.
It has no command to mark a conflict resolved or to clear the
coordinator journal. It does not publish an initial or advanced
snapshot. A conflict-only run has no expected final inventory and the
replacement action never completes as an installation.

Ordinary journals continue to serialize in v9. The conflict record
alone enables v10, as a checksummed extension following the v9 body.
The current reader retains v1–v9 support. Older software rejects
v10 rather than replaying the conflict as a synchronized operation.
Snapshot and CURRENT formats are unchanged. Existing unfinished
Windows replacements are not offered for replay. Artifact
directory-entry persistence after power loss is not guaranteed by
the existing NTFS contract. If a surviving journal points to a
missing artifact, recovery fails closed. Process-abort handling is
a separate claim from power-loss durability.

## Native test entry points

On a Windows/MSVC x64 checkout with the local source and test changes,
run `artifacts/2p/v1/run-native.ps1` from Developer PowerShell.
It uses a new local NTFS build directory below `LOCALAPPDATA`,
captures build and CTest output separately, and reruns the two
target suites for Debug and Release.

The equivalent commands from Developer PowerShell, with a new
directory on local NTFS:

```powershell
$build = Join-Path $env:LOCALAPPDATA ("synctoy-ng-builds/2p-" + [guid]::NewGuid())
cmake -S . -B $build -G "Visual Studio 18 2026" -A x64 -DBUILD_TESTING=ON
foreach ($config in 'Debug','Release') {
    cmake --build $build --config $config
    if ($LASTEXITCODE -ne 0) { throw "Build failed ($config)" }
    ctest --test-dir $build -C $config -V --output-on-failure
    ctest --test-dir $build -C $config -V --output-on-failure --no-tests=error -R '^(ntfs_replacement_regression_tests|sync_cli_tests)$'
}
```
 The optional UNC test uses
its normal skip behavior because the launcher does not configure
a share. The C++ regression covers an independent process
substituting a byte-identical target. The CLI regression exits in
the child immediately after the stage flush, tries a foreign
byte-identical replacement at the artifact path, then restores
the original artifact for an explicit recovery confirmation.
