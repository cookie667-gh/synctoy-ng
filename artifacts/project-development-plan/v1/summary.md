# SyncToy-NG development inventory and acceleration plan

**Date:** 2026-12-26  
**Repository:** `cookie667-gh/synctoy-ng`  
**Inspected branch:** `codex/2c1-unc-smb-tests`  
**Inspected HEAD:** `7e91db631a34566d4ec94038e7263b3827c44cab`  
**Inspection type:** GitHub repository, branch graph, source tree, project instructions, documentation and work-package records. No source or test files changed.

## Executive result

Use `codex/2c1-unc-smb-tests` as the single active integration branch. Start all new implementation work from its exact current HEAD. Use short-lived task branches and isolated worktrees only for genuinely independent work. Integrate one task at a time and verify immediately. Do not use `main` as a parallel development base or repeatedly merge back and forth.

## Repository and branch inventory

At inspection time the remote contained exactly two branches:

| Branch | HEAD | Role |
| --- | --- | --- |
| `codex/2c1-unc-smb-tests` | `7e91db631a34566d4ec94038e7263b3827c44cab` | Active integration branch |
| `main` | `83ef7b786a6d89add1fb3583a5e092a9f06ed99c` | Older release/base branch |

GitHub compare reports the integration branch **39 commits ahead, 0 behind** `main`; the merge base is exactly `83ef7b786a6d89add1fb3583a5e092a9f06ed99c`. There were no open pull requests at inspection time. The branch is not currently split into several active remote feature branches, but the accumulated distance from `main` makes repeated back-and-forth integration undesirable.

The latest integration commit is a merge of the remote integration branch into the local work branch. It has two parents and completed without conflicts. The preceding commits include the orphan conflict-copy guard and its native verification record. The current remote branch therefore contains the published 2p.5 v4 work.

## Project and source structure

The project is C++20 with CMake/CTest. The main components are:

- directory scanning and native filesystem observation;
- paired snapshot codec and snapshot store;
- synchronization preview and approval;
- execution journal, staging, conflict preservation and recovery;
- CLI orchestration;
- scanner, journal, preview, snapshot-store and CLI tests.

The main integration hotspots are:

- `src/snapshot_store.cpp` — large combined store/session/recovery implementation;
- `tests/execution_journal_tests.cpp` — large shared test executable and NTFS regression coverage;
- `tests/sync_cli_tests.cmake` — CLI integration and crash/recovery scenarios;
- `CMakeLists.txt` — central test registration and platform gates.

These files should have one implementation owner at a time. Parallel tasks should prefer separate analysis, test-matrix, documentation, or isolated helper work rather than concurrent edits to these hotspots.

The CMake file registers seven general suites on Linux and two additional Windows-specific suites: NTFS replacement regressions and UNC snapshot-store integration. Therefore a native Windows full run currently contains nine suites. The UNC suite can report an explicit skip if its environment variable is not configured; reports must always distinguish passed, failed, skipped and not run.

## Current project status

The latest 2p.5 v4 result records a native Windows/NTFS build and full CTest run: 9 passed, 0 failed, 0 skipped. The UNC/SMB integration test against the configured share was executed and passed. The published v4 patch adds fail-closed detection of orphan `.synctoy-conflict-*` artifacts when the main execution journal is absent, for both normal and recovery-only entry points.

The earlier 2p.5 recovery analysis identifies the next functional boundary: a secured conflict copy deliberately remains unresolved and blocks further sync. There is no explicit user-directed closeout operation yet. The analysis recommends additional deterministic crash-point coverage and then a separately designed manual resolution/closeout contract. It explicitly rules out automatic target mutation, automatic artifact cleanup, and snapshot advancement as implicit consequences of securing a copy.

Documentation debt: the README's visible project-status section stops at 2p.4 v2 and does not summarize 2p.5 v4, despite the later artifact being present. This should be corrected as part of the next documentation-only publication. Some historical artifact paths referenced in earlier records are not present in the current tree; do not assume those references can be fetched without checking the tree.

## Recommended work packages

### 0. Development workflow and runner
**Purpose:** reduce repeated setup and prevent branch/worktree drift before increasing parallelism.  
**Scope:** PowerShell runner, Git topology report, safe worktree helpers, result/log conventions.  
**Dependencies:** none.  
**Parallelism:** documentation and runner design can proceed independently; implementation of shared project code is not required.  
**Acceptance:** one complete script with START/END, robust Visual Studio environment initialization, Debug/Release configure/build/test, optional native NTFS/UNC tests, exact counts and exit codes, and fail-closed branch/worktree checks. No automatic Git mutation.

### 1. 2p.5 recovery crash-matrix closure
**Purpose:** close the remaining verification gaps around conflict-copy creation and recovery before adding a manual closeout feature.  
**Scope:** enumerate existing crash hooks and CLI cases; map each to durable journal state, artifact identity/content, destination identity and CURRENT; add only missing deterministic NTFS cases.  
**Dependencies:** current v4 integration HEAD.  
**Parallelism:** test-matrix review and documentation can run alongside a read-only implementation audit. Changes to the shared journal test files must be serialized.  
**Acceptance:** native MSVC/NTFS evidence for every selected checkpoint; explicit outcomes and exit codes; no target mutation, no unapproved adoption of identity-less artifacts, and no CURRENT advancement.

### 2. 2p.6 manual conflict-copy resolution contract
**Purpose:** define how a user can resolve a secured conflict without confusing preservation with synchronization completion.  
**Scope:** state machine and CLI/API design first; define choices, required revalidation, journal receipts, crash behavior, artifact retention, audit trail and whether/when a separate later sync is allowed.  
**Dependencies:** 2p.5 crash matrix and recovery invariants.  
**Parallelism:** design, threat review and CLI usability review can be parallel. Implementation waits for the contract decision.  
**Acceptance:** written state-transition table and failure matrix; no implicit deletion, overwrite, CURRENT update or terminal journal transition; explicit confirmation and durable record for every resolution.

### 3. 2p.7 implementation of the approved closeout contract
**Purpose:** implement only the agreed resolution state machine.  
**Scope:** journal schema/transition changes, recovery API/CLI, narrowly scoped tests and docs.  
**Dependencies:** accepted 2p.6 contract.  
**Parallelism:** implementation and independent test review can proceed in separate worktrees only with file ownership boundaries. Central journal/session files remain single-owner.  
**Acceptance:** Linux Debug/Release, native Windows Debug/Release, targeted NTFS crash tests, full nine-suite native run, and separate UNC/SMB result.

### 4. Architecture decomposition (candidate, not immediate)
**Purpose:** reduce future merge conflicts and make ownership boundaries clearer.  
**Scope:** after behavior stabilizes, evaluate extracting coordinator/security, journal persistence, recovery assessment, and conflict staging from `snapshot_store.cpp` into private translation units with narrow internal interfaces.  
**Dependencies:** after 2p.7 or another stable checkpoint.  
**Parallelism:** design and dependency mapping can be done in advance; physical extraction should be one controlled change, not concurrent refactoring.  
**Acceptance:** behavior-preserving refactor, unchanged public API, full platform test matrix and measurable reduction in shared-file contention.

## Branch and integration rules

1. `codex/2c1-unc-smb-tests` is the sole active integration branch.
2. Every task records the exact integration HEAD used as its base.
3. Create a short-lived task branch only when isolation is useful; create it from that exact HEAD.
4. Never start a task from stale `main` or from another unfinished task branch unless it is an explicit dependent task.
5. Before integration, compare merge-base, ahead/behind counts and changed paths; inspect overlap with all active tasks.
6. Integrate one task at a time; build and run targeted tests immediately, then the full required suite.
7. Do not keep completed branches alive. Do not force-push, rewrite history, or use destructive cleanup to resolve drift.
8. Keep `main` untouched until a deliberate release milestone. The present 39-commit gap is intentional accumulated development, not a reason to perform an immediate bulk merge.
9. Preserve native Windows verification as a separate acceptance gate; Linux or Windows cross-builds are not substitutes.
10. Publish documentation/results separately from implementation changes as required by `AGENTS.md`.

## Test and verification status of this inventory

- Repository/branch/tree/document inspection: completed.
- GitHub compare: completed; 39 ahead, 0 behind.
- Builds/tests run for this inventory: 0.
- Source/test/configuration changes: 0.
- Native Windows/NTFS claims: taken only from the published 2p.5 v4 result, not rerun during this inventory.

## Immediate next action

Implement work package 0: a safe, reusable PowerShell development runner and Git drift report. This creates the control plane needed to execute the remaining work packages without repeating the recent reintegration problems.
