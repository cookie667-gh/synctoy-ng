# Repository instructions

These instructions apply to the entire SyncToy NG repository.

## Development workflow

- main is the sole active development and integration branch.
- Start and finish ordinary work on main.
- Fetch and inspect origin/main before starting work.
- Preserve all local modifications and untracked files.
- Use task branches or worktrees only for genuinely independent parallel work.
- Never use force-push, reset, clean or blind overwrite operations.
- Do not automatically switch branches or resolve unexpected divergence.

## Work-package completion

1. Update README, project status documentation and affected documents under docs/.
2. Store reproducible results under artifacts/<work-package>/<version>/.
3. Include summary.md with scope, source revision, environment, commands,
   results, limitations, skipped tests and unresolved issues.
4. Retain relevant configure, build and test logs. Keep Debug and Release separate.
5. Report each test suite by name with passed, failed, skipped and not-run counts.
6. Distinguish native execution, cross-compilation, simulation and tests not run.
7. Do not commit binaries, build directories, caches, secrets or unrelated files.
8. Mark inaccessible tests as not run and state the blocker.
9. Inspect the complete diff and staged changes before every commit.
10. Publish completed and verified work to main only after checking synchronization
    with origin/main and preserving unrelated local work.
11. Report commit SHA, branch, artifact path and remaining unpublished changes.

## Test discipline

- Prefer repeatable scripts and exact commands.
- Keep Debug and Release results separate.
- Record warnings separately from errors.
- Never claim a test passed unless it actually executed successfully.
- Identify the exact source revision tested.
- Never claim native verification from an environment without access to the target.

## Development runner

Use scripts/dev-runner.ps1 for native Windows verification.
It must report Git state, configure and build requested configurations,
run CTest, retain logs and distinguish passed, failed, skipped and not-run tests.
It must not stage, commit, push, reset, clean or switch branches.
See docs/development-runner.md.
