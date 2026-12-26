# SyncToy NG

## Konsolidierungsstand (2026-12-26)

Der Hauptarbeitsbaum wurde auf den aktuellen Integrationsbranch gebracht.
Store, Journal, Recovery, Preview, Runner V2 und ihre Tests sind enthalten.
Debug und Release wurden mit MSVC gebaut; in beiden Konfigurationen bestanden
9/9 CTest-Suites. Der UNC/SMB-Test wurde ausgeführt und bestand. Der zunächst
beobachtete `FileTracker`-Zugriffsfehler trat nur in der eingeschränkten
Ausführung auf; mit angehobener Ausführung konfigurierten beide Builds
erfolgreich. Details und Warnungen stehen im
[Konsolidierungsbericht](artifacts/project-consolidation/v1/summary.md).

SyncToy NG is a C++20 synchronization project. The current CLI scans a
directory, and the core library can encode and validate paired snapshots.

## Build and test

```sh
cmake -S . -B build
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

The build requires CMake 3.25 or newer and a C++20 compiler.

## Current development status

The active integration branch is `codex/2c1-unc-smb-tests`. The current
published 2p.5 v4 result adds fail-closed detection of orphan conflict-copy
artifacts when the execution journal is missing. Native Windows/NTFS
verification passed: 9 CTest suites passed, 0 failed and 0 skipped. The
configured UNC/SMB integration test was executed and passed.
[2p.5 v4 results](artifacts/2p.5/v4/summary.md)

The next planned work is to close the selected recovery crash-matrix checks,
then design an explicit manual conflict-copy resolution contract. A secured
conflict copy remains a preserved artifact requiring manual resolution; it
does not implicitly complete synchronization, mutate the destination, or
advance CURRENT.

The branch and development plan is documented in
[the development and integration workflow](docs/development-workflow.md) and
[the repository inventory and prioritized work packages](artifacts/project-development-plan/v1/summary.md).

## Project documentation

- Snapshot codec, binary format, validation rules, and status of work package
  2b: [Snapshot format v1](docs/snapshot-format.md)
- Snapshot store, CURRENT marker, filesystem checks and UNC/SMB test:
  [Snapshot store](docs/snapshot-store.md)
- Work-package result format and publication rules:
  [Results workflow](docs/results-workflow.md)
- Repository-wide development and publication instructions:
  [AGENTS.md](AGENTS.md)

## Work-package results

Each completed work package records its verification and relevant logs under
`artifacts/<work-package>/<version>/`. The required format and publication
rules are defined in `AGENTS.md` and `docs/results-workflow.md`.
