#Requires -Version 7.0
<#
.SYNOPSIS
Checks main, then builds and tests it on local Windows NTFS.
.PARAMETER AllowDirty
Tests local source changes explicitly. Branch drift still stops the run.
.PARAMETER AllowLocalPatch
Validates the approved local 2p.5 patch. Only its five source files may be dirty;
remote commits since local HEAD must change artifacts/ only.
.PARAMETER RepoRoot
Path to the SyncToy NG checkout. Defaults to the parent of scripts.
#>
[CmdletBinding()]
param(
    [string]$RepoRoot = (Join-Path $PSScriptRoot '..'),
    [switch]$AllowDirty,
    [switch]$AllowLocalPatch,
    [string]$UncRoot,
    [string]$BuildRoot,
    [ValidateSet('Debug', 'Release')]
    [string[]]$Configuration = @('Debug', 'Release'),
    [ValidateSet('Visual Studio 18 2026', 'Visual Studio 17 2022')]
    [string]$Generator = 'Visual Studio 18 2026'
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$expectedBranch = 'main'
function Read-Git {
    param([string[]]$GitArguments)
    $result = & $git --no-optional-locks -C $RepoRoot @GitArguments
    if ($LASTEXITCODE -ne 0) { throw "Git failed ($LASTEXITCODE): $($GitArguments -join ' ')" }
    $result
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

function Invoke-Step {
    param([string]$Label, [string]$Program, [string[]]$Arguments)
    $log = Join-Path $run "$Label.log"
    & $Program @Arguments 2>&1 | Tee-Object -FilePath $log | Out-Host
    $code = $LASTEXITCODE
    $report.steps[$Label] = @{ status = $(if ($code -eq 0) { 'passed' } else { 'failed' }); exitCode = $code }
    $report.warnings += @(Select-String -LiteralPath $log -Pattern '(?i)warning' | ForEach-Object { "$Label $($_.Line)" })
    return $code
}

function Initialize-VisualStudio {
    $locator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (-not (Test-Path -LiteralPath $locator)) {
        $locator = (Get-Command vswhere.exe -CommandType Application | Select-Object -First 1).Source
    }
    $versionRange = if ($Generator -eq 'Visual Studio 18 2026') { '[18.0,19.0)' } else { '[17.0,18.0)' }
    $install = & $locator -latest -products '*' -version $versionRange -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($LASTEXITCODE -ne 0 -or -not $install) { throw "No MSVC x64 installation found for $Generator." }
    $devCmd = Join-Path $install 'Common7/Tools/VsDevCmd.bat'
    if (-not (Test-Path -LiteralPath $devCmd -PathType Leaf)) { throw "Missing $devCmd" }

    $process = [Diagnostics.Process]::new()
    $process.StartInfo.FileName = $env:ComSpec
    $process.StartInfo.Arguments = '/d /s /c ""%SYNCTOY_DEV_CMD%" -no_logo -arch=x64 -host_arch=x64 1>nul && set"'
    $process.StartInfo.Environment['SYNCTOY_DEV_CMD'] = $devCmd
    $process.StartInfo.UseShellExecute = $false
    $process.StartInfo.RedirectStandardOutput = $true
    try {
        $null = $process.Start()
        $output = $process.StandardOutput.ReadToEnd()
        $process.WaitForExit()
        if ($process.ExitCode -ne 0) { throw "VsDevCmd.bat failed ($($process.ExitCode))." }
        foreach ($line in ($output -split '\r?\n')) {
            if ($line -match '^([^=]+)=(.*)$' -and $Matches[1] -ne 'SYNCTOY_DEV_CMD') {
                $name = $Matches[1]
                $old = [Environment]::GetEnvironmentVariable($name)
                if ($old -cne $Matches[2]) {
                    if (-not $savedEnvironment.ContainsKey($name)) { $savedEnvironment[$name] = $old }
                    [Environment]::SetEnvironmentVariable($name, $Matches[2])
                }
            }
        }
        if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64') { throw 'VsDevCmd did not select x64.' }
        $report.tools.visualStudio = $env:VisualStudioVersion
        return $install
    }
    finally { $process.Dispose() }
}

function Read-TestCounts {
    param([string]$Path, [string[]]$Names)
    $counts = [ordered]@{ total = $Names.Count; passed = 0; failed = 0; skipped = 0; notRun = $Names.Count; complete = $false }
    $result = @{ counts = $counts; unc = 'not-run'; issue = $null }
    try {
        [xml]$xml = Get-Content -LiteralPath $Path -Raw
        $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($case in $xml.SelectNodes('//testcase')) {
            $name = $case.GetAttribute('name')
            if ($name -cnotin $Names -or -not $seen.Add($name)) { throw "Unexpected or duplicate JUnit test: $name" }
            $status = if ($case.SelectSingleNode('skipped')) { 'skipped' }
                elseif ($case.SelectSingleNode('failure|error') -or $case.GetAttribute('status') -eq 'fail') { 'failed' }
                elseif ($case.GetAttribute('status') -in @('notrun', 'disabled')) { 'notRun' }
                elseif ($case.GetAttribute('status') -eq 'run') { 'passed' }
                else { throw "Unknown JUnit result for $name" }
            if ($status -ne 'notRun') {
                $counts[$status]++
                $counts.notRun--
            }
            if ($name -ceq 'snapshot_store_unc_tests') { $result.unc = $status }
        }
        $counts.complete = ($seen.Count -eq $Names.Count)
    }
    catch {
        $result.counts = @{ total = $Names.Count; passed = $null; failed = $null; skipped = $null; notRun = $null; complete = $false }
        $result.unc = 'unknown'
        $result.issue = $_.Exception.Message
    }
    return $result
}

$started = [DateTimeOffset]::Now
$report = [ordered]@{
    started = $started.ToString('o'); ended = $null; durationSeconds = $null
    repository = 'cookie667-gh/synctoy-ng'
    git = [ordered]@{ branch = $null; origin = $null; localHead = $null; remoteHead = $null
        advertisedHead = $null; mergeBase = $null; ahead = $null; behind = $null
        localPatch = [bool]$AllowLocalPatch; remoteArtifactDrift = $false
        status = $null; endBranch = $null; endHead = $null; endStatus = $null; allowDirty = [bool]$AllowDirty }
    tools = [ordered]@{ powerShell = $PSVersionTable.PSVersion.ToString() }
    steps = [ordered]@{}; tests = [ordered]@{}; crashMatrix = [ordered]@{}; unc = [ordered]@{ root = $null; source = 'none'; results = [ordered]@{} }
    errors = @(); warnings = @(); notRun = @(); exitCode = 1
}
$configurations = @($Configuration | Select-Object -Unique)
foreach ($config in $configurations) {
    foreach ($phase in 'configure', 'build', 'list', 'ctest') {
        $report.steps["$phase-$config"] = @{ status = 'not-run'; exitCode = $null }
    }
    $report.tests[$config] = @{ total = $null; passed = $null; failed = $null; skipped = $null; notRun = $null; complete = $false }
    $report.unc.results[$config] = 'not-run'
}
$run = $null
$originalState = $false
$savedEnvironment = @{}
foreach ($name in 'TEMP', 'TMP', 'SYNCTOY_TEST_UNC_STORE_ROOT', 'GIT_TERMINAL_PROMPT', 'GCM_INTERACTIVE') {
    $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name)
}
Write-Host "=== START $($started.ToString('o')) | $($report.repository) | expected $expectedBranch ==="
try {
    $git = (Get-Command git -CommandType Application | Select-Object -First 1).Source
    $RepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path
    $RepoRoot = Read-Git @('rev-parse', '--show-toplevel')
    $report.git.origin = Read-Git @('remote', 'get-url', 'origin')
    if ($report.git.origin -notmatch '^(https://github\.com/|git@github\.com:|ssh://git@github\.com/)cookie667-gh/synctoy-ng(\.git)?/?$') {
        throw 'origin does not point to cookie667-gh/synctoy-ng on GitHub.'
    }

    $report.git.branch = Read-Git @('branch', '--show-current')
    $report.git.localHead = Read-Git @('rev-parse', 'HEAD')
    $statusArgs = @('status', '--porcelain=v1', '--untracked-files=all', '--ignore-submodules=none')
    $report.git.status = @(Read-Git $statusArgs)
    $originalState = $true
    Write-Host "Branch: $($report.git.branch) | Local HEAD: $($report.git.localHead)"

    foreach ($directory in @((Join-Path $RepoRoot 'out'), (Join-Path $RepoRoot 'out/dev-runner'))) {
        $existing = Get-Item -LiteralPath $directory -ErrorAction SilentlyContinue
        if ($existing -and ($existing.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Reparse point in report path: $directory"
        }
    }
    if (Read-Git @('ls-files', '--', 'out/dev-runner')) { throw 'Report directory contains tracked files.' }
    $runName = '{0}-{1}' -f $started.ToString('yyyyMMddTHHmmss'), [guid]::NewGuid().ToString('N')
    $run = Join-Path $RepoRoot "out/dev-runner/$runName"
    if (-not (& $git -C $RepoRoot check-ignore -- "$run/summary.json")) {
        $run = $null
        throw 'out/dev-runner must be ignored. Apply the accompanying .gitignore change.'
    }
    $null = New-Item -ItemType Directory -Path $run
    if ($report.git.branch -cne $expectedBranch) { throw "Expected $expectedBranch." }

    $env:GIT_TERMINAL_PROMPT = '0'
    $env:GCM_INTERACTIVE = 'Never'
    $gitLog = Join-Path $run 'git-preflight.log'
    & $git --no-optional-locks -c 'core.sshCommand=ssh -o BatchMode=yes' -C $RepoRoot fetch --no-tags --no-recurse-submodules origin 2>&1 |
        Tee-Object -FilePath $gitLog | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "git fetch failed ($LASTEXITCODE)." }
    $report.tools.git = Read-Git @('--version')
    $report.git.remoteHead = Read-Git @('rev-parse', '--verify', "refs/remotes/origin/$expectedBranch")
    $advertised = Read-Git @('-c', 'core.sshCommand=ssh -o BatchMode=yes', 'ls-remote', '--exit-code', 'origin', "refs/heads/$expectedBranch")
    $report.git.advertisedHead = ($advertised -split '\s+')[0]
    $head = $report.git.localHead
    $remote = $report.git.remoteHead
    $counts = (Read-Git @('rev-list', '--left-right', '--count', "$head...${remote}")) -split '\s+'
    $report.git.ahead = [int]$counts[0]
    $report.git.behind = [int]$counts[1]
    $report.git.mergeBase = & $git --no-optional-locks -C $RepoRoot merge-base $head $remote
    if ($LASTEXITCODE -eq 1) { $report.git.mergeBase = $null }
    elseif ($LASTEXITCODE -ne 0) { throw "git merge-base failed ($LASTEXITCODE)." }
    Write-Host "Remote HEAD: $remote | Ahead: $($counts[0]) | Behind: $($counts[1]) | Merge base: $($report.git.mergeBase)"
    if ($report.git.advertisedHead -ne $remote) { throw 'Remote branch changed during preflight.' }
    if ($head -ne $remote) {
        if (-not $AllowLocalPatch) { throw 'Branch drift detected. No build was started.' }
        if ($report.git.ahead -ne 0 -or -not $report.git.behind) {
            throw 'Local-patch mode requires local HEAD to be behind origin/main, with no local commits.'
        }
        $remotePaths = @(Read-Git @('diff', '--name-only', "$head..$remote"))
        if (-not $remotePaths.Count -or @($remotePaths | Where-Object { $_ -notlike 'artifacts/*' }).Count) {
            throw 'Local-patch mode permits remote drift only when every remote change is under artifacts/.'
        }
        $report.git.remoteArtifactDrift = $true
    }
    if ($report.git.status.Count) {
        if ($AllowLocalPatch) {
            $allowed = @(
                'CMakeLists.txt',
                'src/execution_staging.h',
                'src/snapshot_store.cpp',
                'tests/execution_journal_tests.cpp',
                'tests/sync_cli_tests.cmake'
            )
            $dirtyPaths = @(Read-Git @('diff', '--name-only', 'HEAD'))
            $untracked = @(Read-Git @('ls-files', '--others', '--exclude-standard'))
            $unexpected = @($dirtyPaths | Where-Object { $_ -notin $allowed })
            if ($unexpected.Count -or $untracked.Count) {
                throw "Local-patch mode found unexpected changes. Modified: $($unexpected -join ', '); untracked: $($untracked -join ', ')"
            }
            $null = Read-Git @('diff', '--check', 'HEAD')
            if (-not $dirtyPaths.Count) { throw 'AllowLocalPatch was selected, but no approved local patch is present.' }
        }
        elseif (-not $AllowDirty) {
            throw 'Working tree is dirty. Use -AllowDirty only for intentional local changes.'
        }
    }
    elseif ($AllowLocalPatch) {
        throw 'AllowLocalPatch requires the approved local 2p.5 patch in the working tree.'
    }

    if ($PSBoundParameters.ContainsKey('UncRoot')) {
        $report.unc.root = $UncRoot
        $report.unc.source = 'parameter'
    }
    elseif ($env:SYNCTOY_TEST_UNC_STORE_ROOT) {
        $report.unc.root = $env:SYNCTOY_TEST_UNC_STORE_ROOT
        $report.unc.source = 'environment'
    }
    if ($report.unc.root -and $report.unc.root -notmatch '^\\\\(?![?.]\\)[^\\/]+\\[^\\/]+') {
        throw 'UncRoot must be a UNC share path.'
    }
    if (-not $IsWindows -or [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'X64') {
        throw 'Native x64 Windows is required for this runner.'
    }
    Assert-LocalNtfs $RepoRoot
    Assert-LocalNtfs $run
    $buildBase = $run
    if ($BuildRoot) {
        $buildRootPath = (Resolve-Path -LiteralPath $BuildRoot).Path
        Assert-LocalNtfs $buildRootPath
        $relative = [IO.Path]::GetRelativePath($RepoRoot, $buildRootPath)
        if (-not [IO.Path]::IsPathRooted($relative) -and $relative -ne '..' -and -not $relative.StartsWith('..\')) {
            throw 'An explicit BuildRoot must be outside the checkout.'
        }
        $buildBase = (New-Item -ItemType Directory -Path (Join-Path $buildRootPath $runName)).FullName
    }

    $install = Initialize-VisualStudio
    $env:SYNCTOY_TEST_UNC_STORE_ROOT = $report.unc.root
    if (-not $report.unc.root) { Write-Host 'UNC test will be skipped: no share configured.' }
    $cmake = (Get-Command cmake -CommandType Application | Select-Object -First 1).Source
    $ctest = (Get-Command ctest -CommandType Application | Select-Object -First 1).Source
    $cl = (Get-Command cl.exe -CommandType Application | Select-Object -First 1).Source
    $report.tools.msvc = (Get-Item -LiteralPath $cl).VersionInfo.ProductVersion
    foreach ($tool in @(@{ name = 'cmake'; path = $cmake }, @{ name = 'ctest'; path = $ctest })) {
        if ((Invoke-Step "$($tool.name)-version" $tool.path @('--version')) -ne 0) { throw "Cannot query $($tool.name)." }
        $report.tools[$tool.name] = Get-Content -LiteralPath (Join-Path $run "$($tool.name)-version.log") -TotalCount 1
    }

    foreach ($config in $configurations) {
        $build = Join-Path $buildBase "build-$config"
        $env:TEMP = (New-Item -ItemType Directory -Path (Join-Path $buildBase "fixtures-$config")).FullName
        $env:TMP = $env:TEMP
        if ((Invoke-Step "configure-$config" $cmake @('-S', $RepoRoot, '-B', $build, '-G', $Generator, '-A', 'x64',
            "-DCMAKE_GENERATOR_INSTANCE=$install", '-DBUILD_TESTING=ON', '-DSYNCTOY_ENABLE_INTEGRATION_TESTS=OFF')) -ne 0) {
            $report.errors += "$config configure failed."
            continue
        }
        $compiler = Get-ChildItem (Join-Path $build 'CMakeFiles') -Recurse -Filter CMakeCXXCompiler.cmake | Select-Object -First 1
        $system = Get-ChildItem (Join-Path $build 'CMakeFiles') -Recurse -Filter CMakeSystem.cmake | Select-Object -First 1
        if (-not $compiler -or -not $system -or
            (Get-Content -LiteralPath $compiler.FullName -Raw) -notmatch 'set\(CMAKE_CXX_COMPILER_ID "MSVC"\)' -or
            (Get-Content -LiteralPath $system.FullName -Raw) -notmatch 'set\(CMAKE_CROSSCOMPILING "FALSE"\)') {
            $report.errors += "CMake did not select native MSVC for $config."
            continue
        }
        Copy-Item -LiteralPath $compiler.FullName -Destination (Join-Path $run "$config-compiler.txt")

        $testArgs = @('--test-dir', $build, '-C', $config)
        $inventory = & $ctest @testArgs --show-only=json-v1 2> (Join-Path $run "$config-inventory.stderr.log")
        $code = $LASTEXITCODE
        $inventory | Set-Content -LiteralPath (Join-Path $run "$config-inventory.json")
        $report.steps["list-$config"] = @{ status = 'failed'; exitCode = $code }
        if ($code -ne 0) { $report.errors += "$config CTest discovery failed."; continue }
        $names = @(($inventory -join "`n" | ConvertFrom-Json).tests | ForEach-Object { $_.name })
        if (-not $names.Count -or 'snapshot_store_unc_tests' -cnotin $names) {
            $report.errors += "$config CTest inventory is empty or lacks the UNC suite."
            continue
        }
        $report.steps["list-$config"].status = 'passed'
        $report.tests[$config] = @{ total = $names.Count; passed = 0; failed = 0; skipped = 0; notRun = $names.Count; complete = $true }
        $report.crashMatrix[$config] = [ordered]@{ journal = 'not-run'; reserved = 'not-run'; file = 'not-run'; created = 'not-run'; partial = 'not-run'; flushed = 'not-run'; ready = 'not-run'; 'recovery-attempt' = 'not-run'; 'recovery-flush' = 'not-run'; 'recovery-ready' = 'not-run' }
        if ((Invoke-Step "build-$config" $cmake @('--build', $build, '--config', $config)) -ne 0) {
            $report.errors += "$config build failed."
            continue
        }
        $junit = Join-Path $run "$config.xml"
        $code = Invoke-Step "ctest-$config" $ctest ($testArgs + @('--verbose', '--output-on-failure',
            '--no-tests=error', '--output-junit', $junit))
        $result = Read-TestCounts $junit $names
        $report.tests[$config] = $result.counts
        if ($AllowLocalPatch) {
            $expectedPhases = @('journal', 'reserved', 'file', 'created', 'partial', 'flushed', 'ready',
                'recovery-attempt', 'recovery-flush', 'recovery-ready')
            $ctestLog = Join-Path $run "ctest-$config.log"
            $matrixOutput = @(Select-String -LiteralPath $ctestLog -Pattern 'PASS: NTFS conflict recovery checkpoint ([a-z-]+)' |
                ForEach-Object { $_.Matches[0].Groups[1].Value })
            foreach ($phase in $expectedPhases) {
                $report.crashMatrix[$config][$phase] = if ($phase -in $matrixOutput) { 'passed' } else { 'not-observed' }
            }
            $missingPhases = @($expectedPhases | Where-Object { $_ -notin $matrixOutput })
            if ($missingPhases.Count) {
                $report.errors += "$config 2p.5 crash matrix incomplete; missing: $($missingPhases -join ', ')."
            }
        }
        $report.unc.results[$config] = $result.unc
        if ($result.issue) { $report.warnings += "$config JUnit: $($result.issue)" }
        $expectedUnc = if ($report.unc.root) { 'passed' } else { 'skipped' }
        if ($code -ne 0 -or -not $result.counts.complete -or $result.counts.notRun -or $result.counts.failed -or $result.unc -ne $expectedUnc) {
            $report.errors += "$config CTest verification failed or is incomplete (exit $code, UNC $($result.unc))."
        }
    }
}
catch {
    $report.errors += $_.Exception.Message
}
finally {
    if ($originalState) {
        try {
            $report.git.endHead = Read-Git @('rev-parse', 'HEAD')
            $report.git.endBranch = Read-Git @('branch', '--show-current')
            $report.git.endStatus = @(Read-Git $statusArgs)
            if ($report.git.localHead -ne $report.git.endHead -or $report.git.branch -cne $report.git.endBranch -or
                ($report.git.status -join "`n") -cne ($report.git.endStatus -join "`n")) {
                $report.errors += 'Checkout state changed during the run.'
            }
        }
        catch { $report.errors += "Final Git check: $($_.Exception.Message)" }
    }
    foreach ($name in $savedEnvironment.Keys) { [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name]) }
    $report.notRun = @($report.steps.Keys | Where-Object { $report.steps[$_].status -eq 'not-run' })
    $now = [DateTimeOffset]::Now
    $report.ended = $now.ToString('o')
    $report.durationSeconds = [Math]::Round(($now - $started).TotalSeconds, 3)
    $report.exitCode = [int]($report.errors.Count -gt 0)
    try {
        if ($run -and (Test-Path -LiteralPath $run -PathType Container)) {
            $report.git | ConvertTo-Json -Depth 6 | Add-Content -LiteralPath (Join-Path $run 'git-preflight.log')
            $report | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $run 'summary.json')
            $lines = @("Exit code: $($report.exitCode)", "Branch: $($report.git.branch)", "HEAD: $($report.git.localHead)")
            foreach ($config in $configurations) {
                $test = $report.tests[$config]
                $numbers = if ($test.complete) {
                    "total=$($test.total), passed=$($test.passed), failed=$($test.failed), skipped=$($test.skipped), not run=$($test.notRun)"
                } else { 'test counts incomplete' }
                $lines += "$config $numbers | UNC: $($report.unc.results[$config])"
                if ($report.crashMatrix.Contains($config)) {
                    foreach ($phase in $report.crashMatrix[$config].Keys) {
                        $lines += "  crash-$phase=$($report.crashMatrix[$config][$phase])"
                    }
                }
            }
            if ($report.notRun.Count) { $lines += "Not run: $($report.notRun -join ', ')" }
            $lines + $report.errors | Set-Content -LiteralPath (Join-Path $run 'summary.txt')
            Write-Host "Logs: $run"
        }
    }
    catch {
        $report.exitCode = 1
        $report.errors += "Report write failed: $($_.Exception.Message)"
    }
    $report.errors | ForEach-Object { [Console]::Error.WriteLine($_) }
    Write-Host "=== END $($now.ToString('o')) | exit $($report.exitCode) | $($report.durationSeconds)s ==="
}
exit $report.exitCode
