# Development and branch integration workflow

## Purpose

Keep parallel development fast without allowing worktrees and branches to drift apart. The current integration branch is `codex/2c1-unc-smb-tests`. It remains the sole integration base until a deliberate release-level integration into `main` is authorized.

## Branch roles

- `main`: release/integration destination. Do not use it as the starting point for active work while the integration branch contains unpublished development.
- `codex/2c1-unc-smb-tests`: current integration branch and source of truth for active development.
- `codex/wp/<package>-<topic>`: short-lived task branch, created from the exact current integration HEAD only when isolation is useful.
- Worktrees: one per parallel task branch. Never let two workers edit the same worktree.

Do not create long-lived parallel feature branches. A task branch must identify its base commit and intended integration target in its result summary.

## Start gate

Before starting any task:

1. Fetch the remote.
2. Confirm the integration branch exists and record its exact HEAD.
3. Confirm the local integration worktree has no unrelated changes that could be overwritten. Preserve all pre-existing changes.
4. Record the base commit in the task report.
5. If the integration branch moved since task planning, re-evaluate the task against the new HEAD before editing.
6. If the branch is missing, unexpectedly rewritten, or has diverged from its expected remote, stop and report. Never silently switch to `main`.

Useful checks:

```sh
git fetch origin
git status --short --branch
git rev-parse HEAD
git rev-parse origin/codex/2c1-unc-smb-tests
git rev-list --left-right --count origin/codex/2c1-unc-smb-tests...HEAD
git merge-base HEAD origin/codex/2c1-unc-smb-tests
```

The left/right count is interpreted as remote-only commits first, local-only commits second. Do not treat a clean worktree as proof that the branch is synchronized.

## Parallel work rules

Parallelize analysis, test design, documentation, and implementation only when their outputs are independently reviewable.

- Prefer parallel analysis/test-design/documentation while one implementation stream owns shared production files.
- Assign explicit file ownership. In particular, avoid concurrent edits to `src/snapshot_store.cpp`, `tests/execution_journal_tests.cpp`, `tests/sync_cli_tests.cmake`, and `CMakeLists.txt` unless the tasks are deliberately serialized.
- If two tasks need the same central file, split by sequential checkpoints or have one integration owner apply both changes.
- Every task branch is created from the same recorded integration HEAD. If the integration branch advances, rebase/merge only after reviewing the intervening diff and confirming the task's base.
- Keep task branches short-lived. Integrate completed tasks promptly; do not stack several unfinished branches.

## Integration gate

Before integrating a task branch:

1. Fetch and record the latest integration HEAD.
2. Verify the task branch's merge base and ahead/behind counts.
3. Review the complete changed-file list and diff, including generated files.
4. Identify overlapping paths with other active tasks.
5. Check the merge result in a disposable integration worktree or use `git merge-tree --write-tree` where supported.
6. Integrate one task at a time; build and run the relevant tests immediately.
7. Run the full required test matrix before declaring the work package complete.
8. Remove a task worktree/branch only after successful integration and verification, and only if it contains no unique work.

Never use force-push, reset, clean, or an overwrite strategy to make integration easier. Do not commit or push implementation changes without the user's explicit authorization. Documentation/results-only publication follows `AGENTS.md`.

## Drift report

Every task report and integration report must state:

- integration branch and exact HEAD at task start and finish;
- task branch and exact base commit;
- merge-base SHA;
- remote-only/local-only commit counts;
- changed paths and path overlaps;
- merge/check result;
- tests executed, passed, failed, skipped, and not run;
- any remaining local or unpublished changes.

A task is not integrated merely because its patch applies or its branch can be pushed.

## Main integration policy

The current branch is 39 commits ahead of `main` and 0 behind, with `main` as the merge base at the time of this inventory. Do not periodically merge the active branch back and forth with `main`. Keep active work on the integration branch; integrate to `main` only at an explicitly chosen release milestone after reviewing the complete accumulated change and running the release verification matrix.

## Development runner

Use one maintained PowerShell runner rather than pasted console fragments. It must have explicit START/END markers, initialize the Visual Studio developer environment, record Git topology and worktree state, configure/build Debug and Release, run CTest, run native NTFS and UNC checks when available, preserve full logs, and report passed/failed/skipped/not-run counts and exit codes. The runner must fail closed on unexpected branch drift or unrelated worktree changes. It must not stage, commit, push, reset, clean, or switch branches automatically.

See the [runner setup and result guide](development-runner.md) for [`scripts/dev-runner.ps1`](../scripts/dev-runner.ps1).
