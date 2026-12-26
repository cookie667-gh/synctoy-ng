# PowerShell development runner

The standard native Windows verification entry point is scripts/dev-runner.ps1.

## Requirements

- PowerShell 7, Git, CMake and CTest 3.25 or newer.
- Visual Studio or Build Tools with the MSVC x64 workload.
- Repository and build directory on fixed local NTFS.

## Workflow

main is the sole ordinary development and integration branch.
Fetch and inspect origin/main before starting work. Preserve all local changes.
The runner requires local main and origin/main to be aligned.
It refuses a dirty worktree by default.
It does not fetch, pull, switch branches, stage, commit, push, reset or clean.

## Usage

```powershell
pwsh -NoProfile -File .\scripts\dev-runner.ps1
pwsh -NoProfile -File .\scripts\dev-runner.ps1 -Configuration Debug
pwsh -NoProfile -File .\scripts\dev-runner.ps1 -Configuration Debug,Release -UncRoot '\\server\share'
```

Debug and Release are run by default. -Configuration selects either or both.
-UncRoot configures the UNC/SMB test share. Alternatively set
SYNCTOY_TEST_UNC_STORE_ROOT. Without a share, UNC tests may be skipped.
With a share configured, the runner requires the UNC test to pass.
-AllowDirty is only for intentional local changes; it does not bypass
branch or remote synchronization checks.

## Reports

Each run writes to a unique directory under out/dev-runner/. Reports include
preflight information, configure/build/test logs, JUnit output and separate
passed, failed, skipped and not-run counts.

## Native verification already completed

On 2026-12-26, consolidated main was tested natively on Windows x64
with MSVC 19.50 and CMake 4.4.4 using direct CMake/CTest invocation,
not this runner:

- Debug: 9 passed, 0 failed, 0 skipped, 0 not run.
- Release: 9 passed, 0 failed, 0 skipped, 0 not run.
- UNC/SMB suite: configured and executed successfully.

The runner itself still needs its first complete native run.
See ../artifacts/project-consolidation/v1/summary.md and its logs directory.
