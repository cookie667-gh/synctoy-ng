#Requires -Version 7.0
<#
.SYNOPSIS
Checks the integration branch, then builds and tests it on local Windows NTFS.
.PARAMETER AllowDirty
Tests local source changes explicitly. Branch drift still stops the run.
.PARAMETER RepoRoot
Path to the SyncToy NG checkout. Defaults to the parent of scripts.
#>
[CmdletBinding()]
param(
    [string]$RepoRoot = (Join-Path $PSScriptRoot '..'),
    [switch]$AllowDirty,
    [ValidateSet('Debug', 'Release')]
    [string[]]$Configuration = @('Debug', 'Release'),
    [ValidateSet('Visual Studio 18 2026', 'Visual Studio 17 2022')]
    [string]$Generator = 'Visual Studio 18 2026'
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$expectedBranch = 'codex/2c1-unc-smb-tests'
$git = (Get-Command git -CommandType Application | Select-Object -First 1).Source
$RepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path

function Read-Git {
    param([string[]]$GitArguments)
    $result = & $git --no-optional-locks -C $RepoRoot @GitArguments
    if ($LASTEXITCODE -ne 0) { throw "Git failed ($LASTEXITCODE): $($GitArguments -join ' ')" }
    $result
}

$RepoRoot = Read-Git @('rev-parse', '--show-toplevel')
$origin = Read-Git @('remote', 'get-url', 'origin')
if ($origin -notmatch '^(https://github\.com/|git@github\.com:|ssh://git@github\.com/)cookie667-gh/synctoy-ng(\.git)?/?$') {
    throw 'origin does not point to cookie667-gh/synctoy-ng on GitHub.'
}
$branch = Read-Git @('branch', '--show-current')
$head = Read-Git @('rev-parse', 'HEAD')
$status = @(Read-Git @('status', '--porcelain=v1', '--untracked-files=all', '--ignore-submodules=none'))
Write-Host "Branch: $branch | Local HEAD: $head"
$status | ForEach-Object { Write-Host $_ }
if ($branch -cne $expectedBranch) { throw "Expected $expectedBranch." }

Read-Git @('fetch', '--no-tags', '--no-recurse-submodules', 'origin')
$remote = Read-Git @('rev-parse', '--verify', "refs/remotes/origin/$expectedBranch")
$advertised = Read-Git @('ls-remote', '--exit-code', 'origin', "refs/heads/$expectedBranch")
$counts = (Read-Git @('rev-list', '--left-right', '--count', "$head...${remote}")) -split '\s+'
$mergeBase = & $git --no-optional-locks -C $RepoRoot merge-base $head $remote
if ($LASTEXITCODE -eq 1) { $mergeBase = '<none>' }
elseif ($LASTEXITCODE -ne 0) { throw "git merge-base failed ($LASTEXITCODE)." }

$gitSummary = @(
    "Branch: $branch"
    "Local HEAD: $head"
    "Fetched remote HEAD: $remote"
    "Advertised remote HEAD: $($advertised -split '\s+' | Select-Object -First 1)"
    "Ahead: $($counts[0])"
    "Behind: $($counts[1])"
    "Merge base: $mergeBase"
    "AllowDirty: $AllowDirty"
    'Initial porcelain status:'
) + $status
$gitSummary | ForEach-Object { Write-Host $_ }
if (($advertised -split '\s+')[0] -ne $remote -or $head -ne $remote) {
    throw 'Branch drift detected. No build was started.'
}
if ($status.Count -gt 0 -and -not $AllowDirty) {
    throw 'Working tree is dirty. Use -AllowDirty only to test intentional local changes.'
}
if (-not $IsWindows -or [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'X64') {
    throw 'Native x64 Windows is required for this runner.'
}

function Assert-LocalNtfs {
    param([string]$Path)
    $directory = Get-Item -LiteralPath $Path
    $drive = [IO.DriveInfo]::new($directory.Root.FullName)
    if ($drive.DriveType -ne 'Fixed' -or $drive.DriveFormat -ne 'NTFS') {
        throw "Expected a fixed local NTFS volume: $Path"
    }
    for (; $null -ne $directory; $directory = $directory.Parent) {
        if ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Reparse point in test path: $($directory.FullName)"
        }
    }
}

Assert-LocalNtfs $RepoRoot
Assert-LocalNtfs $env:LOCALAPPDATA
$run = Join-Path $env:LOCALAPPDATA "synctoy-ng-dev-$([guid]::NewGuid().ToString('N'))"
$relative = [IO.Path]::GetRelativePath($RepoRoot, $run)
if (-not [IO.Path]::IsPathRooted($relative) -and -not $relative.StartsWith('..\')) {
    throw 'Run directory must be outside the source checkout.'
}
$null = New-Item -ItemType Directory -Path $run
$gitSummary | Set-Content -LiteralPath (Join-Path $run 'git.txt')
Write-Host "Logs: $run"

function Invoke-Step {
    param([string]$Label, [string]$Program, [string[]]$Arguments)
    & $Program @Arguments 2>&1 | Tee-Object -FilePath (Join-Path $run "$Label.log") | Out-Host
    $code = $LASTEXITCODE
    "$Label $code" | Add-Content -LiteralPath (Join-Path $run 'exit-codes.txt')
    if ($code -ne 0) { throw "$Label failed ($code). See $run." }
}

$cmake = (Get-Command cmake -CommandType Application | Select-Object -First 1).Source
$ctest = (Get-Command ctest -CommandType Application | Select-Object -First 1).Source
$oldTemp, $oldTmp, $oldUnc = $env:TEMP, $env:TMP, $env:SYNCTOY_TEST_UNC_STORE_ROOT
try {
    Remove-Item Env:SYNCTOY_TEST_UNC_STORE_ROOT -ErrorAction SilentlyContinue
    Invoke-Step 'cmake-version' $cmake @('--version')
    Invoke-Step 'ctest-version' $ctest @('--version')
    foreach ($config in ($Configuration | Select-Object -Unique)) {
        $build = Join-Path $run "build-$config"
        $env:TEMP = (New-Item -ItemType Directory -Path (Join-Path $run "fixtures-$config")).FullName
        $env:TMP = $env:TEMP
        Invoke-Step "configure-$config" $cmake @('-S', $RepoRoot, '-B', $build, '-G', $Generator, '-A', 'x64',
            '-DBUILD_TESTING=ON')
        $compiler = Get-ChildItem (Join-Path $build 'CMakeFiles') -Recurse -Filter CMakeCXXCompiler.cmake |
            Select-Object -First 1
        $system = Get-ChildItem (Join-Path $build 'CMakeFiles') -Recurse -Filter CMakeSystem.cmake |
            Select-Object -First 1
        if (-not $compiler -or -not $system -or
            (Get-Content $compiler.FullName -Raw) -notmatch 'set\(CMAKE_CXX_COMPILER_ID "MSVC"\)' -or
            (Get-Content $system.FullName -Raw) -notmatch 'set\(CMAKE_CROSSCOMPILING "FALSE"\)') {
            throw "CMake did not select native MSVC for $config."
        }
        Copy-Item -LiteralPath $compiler.FullName -Destination (Join-Path $run "$config-compiler.txt")
        Invoke-Step "build-$config" $cmake @('--build', $build, '--config', $config)
        Invoke-Step "ctest-$config" $ctest @('--test-dir', $build, '-C', $config, '--verbose',
            '--output-on-failure', '--no-tests=error', '-E', '^snapshot_store_unc_tests$',
            '--output-junit', (Join-Path $run "$config.xml"))
    }
    $finalHead = Read-Git @('rev-parse', 'HEAD')
    $finalBranch = Read-Git @('branch', '--show-current')
    $finalStatus = @(Read-Git @('status', '--porcelain=v1', '--untracked-files=all', '--ignore-submodules=none'))
    if ($head -ne $finalHead -or $branch -cne $finalBranch -or ($status -join "`n") -cne ($finalStatus -join "`n")) {
        throw 'Checkout state changed during the run.'
    }
    Write-Host "Completed: $($Configuration -join ', '). UNC test excluded. Logs: $run"
}
finally {
    $env:TEMP, $env:TMP, $env:SYNCTOY_TEST_UNC_STORE_ROOT = $oldTemp, $oldTmp, $oldUnc
}
