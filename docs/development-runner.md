# PowerShell development runner

This guide describes the extended runner prepared against the integration branch. The extended script and its ignore rule must be present in the checkout to use these options.

## Prerequisites

Use PowerShell 7, Git, CMake and CTest 3.25 or newer, and Visual Studio or Build Tools with the MSVC x64 workload. The checkout and build directories must be on fixed local NTFS. The runner finds Visual Studio with `vswhere.exe` and initializes x64 tools with `VsDevCmd.bat`. Use a normal Windows account and configure noninteractive GitHub authentication before running.

## Usage

```powershell
pwsh -NoProfile -File .\scripts\dev-runner.ps1
pwsh -NoProfile -File .\scripts\dev-runner.ps1 -Configuration Debug -Generator 'Visual Studio 17 2022'
& .\scripts\dev-runner.ps1 -Configuration Debug,Release -UncRoot '\\server\share' -BuildRoot 'D:\builds'
```

- `-Configuration` accepts Debug, Release or both. Both run by default.
- `-Generator` defaults to Visual Studio 18 2026. Select Visual Studio 17 2022 when appropriate.
- `-UncRoot` takes precedence over `SYNCTOY_TEST_UNC_STORE_ROOT`. With neither set, CTest registers and invokes the UNC suite, which reports its configured skip. With a share configured, the runner requires the UNC test to pass.
- `-BuildRoot` optionally points to an existing local NTFS directory outside the checkout. The runner creates a new run directory under it. Reports still go under `out/dev-runner/` in the checkout.
- `-RepoRoot` selects the checkout. It defaults to the directory above the script directory.
- `-AllowDirty` explicitly allows local changes. Branch or remote drift still stops the run. The final check compares Git status, which detects changed status entries but cannot prove dirty file contents stayed byte-identical.

## Results and failures

Each run has a distinct timestamp-and-GUID directory under `out/dev-runner/`. The logs include Git preflight, configure, build and CTest output. `summary.json` records tool versions, Git topology, timing, steps and their exit codes, test counts, UNC status, warnings and errors. `summary.txt` provides the short result. CTest inventories and JUnit files remain available for inspection.

CTest exit 0 can include skips. Counts keep passed, failed, skipped and not run separate. A missing or unreadable JUnit file is marked incomplete. Configure failure leaves the test count unknown. Build failure after successful discovery leaves all discovered tests as not run. The runner attempts the other requested configuration after ordinary configure, build or test failures.

START and END mark the operational run, and the script exits 0 on success or 1 on error. PowerShell itself can reject invalid arguments before running the script. If repository validation or report directory creation fails, diagnostics appear on the console. A forced process termination can interrupt report writing.

Resolve branch mismatch, dirty state, or ahead/behind commits before retrying. Fetch updates remote-tracking refs. The runner performs no branch switch, integration, staging, commit or push. If native MSVC discovery fails, check the selected generator, CMake version and installed workload. If the UNC suite fails, check share access with the same Windows account.

## Verification status

Development started at `87b9a586094b4da0f3249e59b43b9ab7d1bdff5d` on `codex/2c1-unc-smb-tests`, with local and remote aligned. PowerShell 7.5.4 on Linux parsed the script and exercised dirty, wrong-branch, stale-branch, invalid UNC and non-Windows aborts. The early JSON reports recorded the unexecuted steps, and the CTest 3.25 JUnit fixture separated passed, failed, skipped and disabled cases. A missing XML file was reported as incomplete. Native Visual Studio initialization, Windows builds, NTFS and live SMB execution remain pending. Only this guide and the workflow link are published. The script and ignore-rule changes remain local.

## Konsolidierung im Hauptrepository

Runner V2 und seine CMake-/CLI-Integration sind am 2026-12-26 in `main`
integriert. Der native MSVC Debug-/Release-Build und CTest bestanden mit je
9/9 Suites; auch der konfigurierte UNC/SMB-Test lief erfolgreich. Für diese
Verifikation wurden CMake/MSBuild direkt aufgerufen, nicht der Runner selbst.
Der genaue Lauf samt Warnungen steht im
[Konsolidierungsbericht](../artifacts/project-consolidation/v1/summary.md).
