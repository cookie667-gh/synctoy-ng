# Development workflow

## Single development line

`main` is the sole regular development branch and the source of truth.

Work directly in the existing main checkout. Do not create additional
branches or worktrees unless genuinely independent parallel work requires
isolation. Avoid long-lived parallel structures.

## Start of work

1. Confirm the checkout is on `main`.
2. Fetch from `origin`.
3. Check whether local `main` and `origin/main` have diverged.
4. Preserve all existing local changes.
5. Fast-forward to `origin/main` when the working tree permits it.
6. If local changes or divergence prevent a safe update, stop and resolve
   that specific issue without discarding work.

Do not perform recurring inventories of unrelated branches or worktrees.

## Development

Implement the task directly on `main`. Keep changes focused and reviewable.
Run relevant tests during development.

Use a separate branch or worktree only when parallel work would otherwise
cause conflicting edits to shared files. Integrate such work promptly.

## Verification and publication

Use `scripts/dev-runner.ps1` for the native Windows verification.

Before publication:

1. Fetch `origin`.
2. Check that local `main` is based on the current `origin/main`.
3. Review the complete diff and staged files.
4. Run the required tests and record exact passed, failed, skipped and
   not-run counts.
5. Update affected documentation and create the required result bundle
   under `artifacts/<work-package>/<version>/`.
6. Commit and push the completed work to `origin/main`.

Never use reset, clean, force-push or blind overwrite operations to resolve
divergence. Preserve unrelated local changes.

## Drift prevention

Check branch and remote alignment at task start and before publication.
Report the exact commit and any ahead/behind counts when relevant.

Do not turn drift checking into a separate recurring inventory task.
The normal workflow itself must detect divergence early.

## Development runner

Use the maintained PowerShell runner rather than pasted command fragments.
It initializes the Visual Studio environment, records Git state, configures
and builds Debug and Release, runs CTest, and records test counts and logs.

The runner must fail closed on unexpected branch drift or unrelated dirty
worktree state. It must not switch branches, stage, commit, push, reset
or clean automatically.

See [development-runner.md](development-runner.md).
