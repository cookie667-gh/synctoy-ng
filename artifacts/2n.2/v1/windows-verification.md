# 2n.2 | Native MSVC x64 verification

Use the existing Windows worktree with the 2m and 2n.1 implementation.
The GitHub publication contains test patches and reports. The commit
alone does not contain the uncommitted 2m/2n.1 implementation.

## Select one patch

| Windows worktree | GitHub transfer file | SHA-256 |
| --- | --- | --- |
| 2n.2 already applied, before the assertion correction | [Assertion fix](transfer/2n.2-assertion-fix.patch) | `cb7b18b2571fe1978a62685c040f4519ef555392458fb93bea711a666eb2d2d4` |
| 2m plus 2n.1, without 2n.2 tests | [2n.2 test changes including the assertion fix](transfer/2n.2-tests-from-2n.1.patch) | `b1a80a8411f42f65284e111d8a562c73fc56a7c73db6f46d47db2cb7ac482c63` |

Download the selected raw patch from GitHub and compare its SHA-256.
Apply it from the Windows worktree in the Visual Studio 18 (2026) x64
Developer PowerShell. Use MSVC 19.50, CMake 4.2 or newer and local NTFS.
Existing changes should be reviewed before applying the patch.

```powershell
Set-Location 'D:\Marius\Projekte\synctoy-ng-2n1'
git status --short --branch
$patch = Join-Path (Join-Path $env:USERPROFILE 'Downloads') '2n.2-assertion-fix.patch'
Get-FileHash -LiteralPath $patch -Algorithm SHA256
git apply --check -- "$patch"
if ($LASTEXITCODE -ne 0) { throw 'Patch check failed. Review the worktree.' }
git apply -- "$patch"
if ($LASTEXITCODE -ne 0) { throw 'Patch application failed.' }
```

If the assertion correction is already present, proceed to verification.
The two patches overlap. Choose one based on the actual local files.

## Build and run

The commands use a new temporary directory for the multi-configuration
build and keep separate logs. The UNC suite is optional. Leave
`SYNCTOY_TEST_UNC_STORE_ROOT` unset for an explicit skip if no approved
test share is available.

```powershell
& {
    $PSNativeCommandUseErrorActionPreference = $false
    $repo = (Get-Location).Path
    $out = Join-Path $env:TEMP ('synctoy-2n2-native-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $out -ErrorAction Stop | Out-Null
    $build = Join-Path $out 'build'

    cmake -S $repo -B $build -G 'Visual Studio 18 2026' -A x64 -DBUILD_TESTING=ON 2>&1 |
        Tee-Object -FilePath (Join-Path $out 'configure.log')
    if ($LASTEXITCODE -ne 0) { throw "Configure failed. Logs: $out" }

    foreach ($config in 'Debug', 'Release') {
        cmake --build $build --config $config 2>&1 |
            Tee-Object -FilePath (Join-Path $out "build-$config.log")
        if ($LASTEXITCODE -ne 0) { Write-Host "$config build failed."; continue }

        ctest --test-dir $build -C $config -R '^ntfs_replacement_regression_tests$' --no-tests=error --verbose 2>&1 |
            Tee-Object -FilePath (Join-Path $out "targeted-$config.log")
        $targetedExit = $LASTEXITCODE
        ctest --test-dir $build -C $config --no-tests=error --verbose --output-on-failure 2>&1 |
            Tee-Object -FilePath (Join-Path $out "ctest-$config.log")
        Write-Host "$config targeted=$targetedExit full=$LASTEXITCODE"
    }
    Write-Host "Logs: $out"
}
```

The targeted result is positive only if the suite executes and passes.
It should report A and B succeeding, C returning `0xc0000043` / Win32 32,
and the production refusal and recovery checks passing. The full suite
can still report the known production replacement failure. Record the
two results separately and retain the actual MSVC diagnostics.
