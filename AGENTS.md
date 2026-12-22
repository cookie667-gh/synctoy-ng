# Repository instructions

These instructions apply to the entire SyncToy NG repository.

## Work-package completion and result publication

At the end of every completed work package, leave a reproducible, reviewable record in the repository. Do not rely on chat summaries or files that exist only in a local or cloud workspace.

1. Update `README.md`, the project status documentation and every affected technical document under `docs/`.
2. Create or update a result bundle at `artifacts/<work-package>/<version>/`. Use stable identifiers, for example `artifacts/2n/2n.1/`.
3. Every result bundle must contain at least:
   - `summary.md`: scope, source revision/commit, environment, exact commands or scripts used, results, limitations, skipped tests and unresolved issues.
   - Relevant text logs for configure, build and test execution. Keep Debug and Release separate. Include the full CTest output where reasonably sized; otherwise retain the complete machine-readable test report plus the relevant failure output and explain the omission.
   - A clear distinction between tests executed natively, cross-compiled, simulated, or merely discovered/listed. A cross-build is never evidence that a Windows executable ran.
4. Record each test suite by name and outcome. Report counts (passed, failed, skipped/not run) and exit codes. Never describe a test as passed unless it actually executed successfully.
5. For platform-specific work, report each platform separately. In particular distinguish Linux, Windows cross-builds, native Windows/MSVC/NTFS, and UNC/SMB integration. State the host OS, architecture, compiler/toolchain and relevant versions.
6. Include useful diagnostic output, but do not commit binaries, build directories, caches, crash dumps, secrets, access tokens, private keys, personal account data, or unrelated machine-specific files. Redact personal usernames and sensitive absolute paths from logs where practical. Keep committed logs reasonably sized; if a raw log is too large, retain a concise failure excerpt and machine-readable summary and document where the full log remains.
7. If a test could not run because the required machine, toolchain, device, service or share is inaccessible, mark it **not run** and state the blocker. Do not substitute a different environment without clearly labelling it.
8. Keep documentation/result publication separate from implementation publication:
   - At the end of each work package or project investigation, automatically create and push a separate documentation-and-results-only commit. Publish the evidence available when verification is blocked and record which checks remain open. No additional confirmation is needed unless the user restricts publication for that task.
   - Do not include source-code, test-code, build-system or configuration implementation changes in that publication unless the user has separately authorized those changes.
   - Do not push to `main`, merge branches, rewrite history, force-push, or create a pull request unless explicitly authorized.
   - Use the existing work branch `codex/2c1-unc-smb-tests` for this project. If it is unavailable or has diverged unexpectedly, stop and report rather than silently switching branches.
9. Preserve unrelated and pre-existing local changes. Inspect the worktree and staged diff before committing. Never use destructive cleanup to make the worktree clean.
10. After publication, report the documentation/results commit SHA, branch, artifact path and a short outcome summary. Clearly identify any implementation changes that remain local or unpublished.

## Test discipline

- Prefer repeatable scripts and exact commands over manual, undocumented steps.
- Keep Debug and Release results separate.
- Record warnings separately from errors, including whether a previously reported warning remains.
- Optional tests may be skipped only with an explicit reason.
- A test report must identify the exact source revision tested. If the tested worktree contains uncommitted changes, say so and record the base commit plus a concise description or patch identifier for those changes.
- Never claim native verification from a cloud Linux session that cannot access the target Windows checkout or hardware.
