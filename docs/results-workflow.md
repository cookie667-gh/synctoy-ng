# Work-package results and GitHub publication

This document defines the standard result-bundle layout and publication procedure for SyncToy NG. Repository-wide mandatory instructions are in [AGENTS.md](../AGENTS.md).

## Result bundle layout

Use one folder per work package and version:

```text
artifacts/
  <work-package>/
    <version>/
      summary.md
      logs/
        configure-debug.log
        build-debug.log
        ctest-debug.log
        configure-release.log
        build-release.log
        ctest-release.log
```

Include only logs relevant to the work package. Adapt names for non-CMake or non-CTest workflows, but keep platform/configuration distinctions explicit. Do not add empty or misleading log files for steps that did not run.

## Required summary fields

Each `summary.md` records:

- Work package and version.
- Date/time (with timezone), branch and exact source commit.
- Whether the tested worktree was clean; identify uncommitted changes if not.
- Host OS, architecture, compiler/toolchain and relevant tool versions.
- Exact commands/scripts or a link to the committed script.
- Build result for each configuration.
- Test suite names and individual outcomes, totals and exit codes.
- Warnings, especially previously tracked warnings.
- Skipped and not-run tests with reasons.
- Known limitations, failures and next required verification.
- Links to the relevant technical documentation.

## Publication sequence

1. Finish implementation and tests without mixing unrelated changes.
2. Generate the result bundle from the actual run outputs. Do not reconstruct logs or results from memory.
3. Update README/status and affected technical documentation.
4. Inspect the worktree and staged diff; ensure the publication contains only documentation and result artifacts.
5. Automatically commit and push that documentation/results-only change to `codex/2c1-unc-smb-tests` when a work package or project investigation is complete, unless the user restricts publication for that task.
6. Report the resulting commit SHA and artifact path in the task summary.

Source-code and test-code publication is a separate action and still requires the user's explicit approval. If the native platform is unavailable, publish the truthful partial result and leave native verification explicitly pending.
