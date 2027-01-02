#requires -Version 5.1
[CmdletBinding()]
param(
    [string] $OutputRoot,
    [switch] $PrepareOnly
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$revision = '0ebda991f6008855bf29da0c6ec52d402534ea61'
$basis = 'c838566b7d61e08e88714f6c7f7ba9dd65ea1336'
$branch = 'codex/2c1-unc-smb-tests'
$hash = '133d2c502a1de9159dc5efe3dd9f2e3024c8b107261f17bce476527779e854e0'
$probe = 'artifacts/2n.6/v1/ntfs_lock_probe.cpp'
$onWindows = [Environment]::OSVersion.Platform -eq [PlatformID]::Win32NT
if (!$OutputRoot) {
    $OutputRoot = if ($onWindows) { $env:LOCALAPPDATA } else { [IO.Path]::GetTempPath() }
}
$run = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) ("2p7-" + [guid]::NewGuid().ToString('N'))
$repo = Join-Path $run 'repo'
$log = Join-Path $run 'logs'
[void][IO.Directory]::CreateDirectory($log)
Write-Host "Results: $run"
$script:sequence = 0

function Quote-Argument([string] $Value) {
    # Windows argv escaping, including backslashes before quotes and the closing quote.
    '"' + ($Value -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
}

function Invoke-Logged {
    param([string] $Tool, [string[]] $Argv, [string] $Folder, [string] $Label)
    $script:sequence++
    $prefix = Join-Path $log ('{0:d3}-{1}' -f $script:sequence, $Label)
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $Tool
    $info.Arguments = ($Argv | ForEach-Object { Quote-Argument $_ }) -join ' '
    $info.WorkingDirectory = $Folder
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    if ($Tool -eq $git) {
        foreach ($name in @($info.EnvironmentVariables.Keys)) {
            if ($name -like 'GIT_*') { [void]$info.EnvironmentVariables.Remove($name) }
        }
        $info.EnvironmentVariables['GIT_CONFIG_NOSYSTEM'] = '1'
        $info.EnvironmentVariables['GIT_CONFIG_GLOBAL'] = Join-Path $run 'no-global-config'
        $info.EnvironmentVariables['GIT_TERMINAL_PROMPT'] = '0'
    }
    $process = New-Object Diagnostics.Process
    $process.StartInfo = $info
    $stdout = [IO.File]::Create("$prefix.stdout")
    $stderr = [IO.File]::Create("$prefix.stderr")
    try {
        $Tool + ' ' + $info.Arguments | Set-Content -LiteralPath "$prefix.command"
        [void]$process.Start()
        $outTask = $process.StandardOutput.BaseStream.CopyToAsync($stdout)
        $errTask = $process.StandardError.BaseStream.CopyToAsync($stderr)
        $process.WaitForExit()
        [void]$outTask.GetAwaiter().GetResult()
        [void]$errTask.GetAwaiter().GetResult()
        $code = $process.ExitCode
        "exit=$code" | Add-Content -LiteralPath "$prefix.command"
    } finally {
        $stdout.Dispose()
        $stderr.Dispose()
        $process.Dispose()
    }
    [pscustomobject]@{ Code = $code; Out = "$prefix.stdout"; Err = "$prefix.stderr" }
}

function Assert-Exit($Result, [string] $Step) {
    if ($Result.Code -ne 0) { throw "$Step exited $($Result.Code). See $($Result.Err)" }
}

function Read-ZeroList([string] $File) {
    [IO.File]::ReadAllText($File).Split([char]0, [StringSplitOptions]::RemoveEmptyEntries)
}

function Assert-Checkout([string] $Head, [string] $ExpectedStatus = '') {
    $headResult = Invoke-Logged $git @('rev-parse', 'HEAD') $repo 'audit-head'
    Assert-Exit $headResult 'rev-parse HEAD'
    if ([IO.File]::ReadAllText($headResult.Out).Trim() -cne $Head) { throw 'Unexpected HEAD' }
    $tree = Invoke-Logged $git @('ls-tree', '-r', '-z', '--name-only', 'HEAD') $repo 'audit-tree'
    $index = Invoke-Logged $git @('ls-files', '-z', '-v') $repo 'audit-index'
    $status = Invoke-Logged $git @('status', '--porcelain=v1', '-z', '--untracked-files=all') $repo 'audit-status'
    Assert-Exit $tree 'ls-tree'
    Assert-Exit $index 'ls-files'
    Assert-Exit $status 'git status'
    $tracked = @(Read-ZeroList $tree.Out)
    $entries = @(Read-ZeroList $index.Out)
    if (!(Test-Path -LiteralPath (Join-Path $repo '.git/index') -PathType Leaf) -or
        $tracked.Count -eq 0 -or $entries.Count -ne $tracked.Count) {
        throw 'Missing or incomplete Git index'
    }
    $indexed = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::Ordinal)
    foreach ($entry in $entries) {
        if (!$entry.StartsWith('H ') -or !$indexed.Add($entry.Substring(2))) {
            throw "Unexpected index entry: $entry"
        }
    }
    foreach ($path in $tracked) {
        if (!$indexed.Contains($path) -or !(Test-Path -LiteralPath (Join-Path $repo $path) -PathType Leaf)) {
            throw "Tracked file missing from index or checkout: $path"
        }
    }
    $actual = @(Read-ZeroList $status.Out) -join "`n"
    if ($actual -cne $ExpectedStatus) { throw "Unexpected Git status: $actual" }
    Write-Host "Checkout verified: $Head ($($tracked.Count) files)"
}

$configs = @('Debug', 'Release')
$cases = @('exchange-restart-install', 'exchange-restart-collision', 'exchange-restart-already-installed')
$rows = foreach ($cfg in $configs) {
    foreach ($name in (@('build') + $cases)) {
        [pscustomobject]@{ Configuration = $cfg; Check = $name; Status = 'NOT RUN'; ExitCode = $null; Detail = '' }
    }
}
$summary = [ordered]@{
    StartedUtc = [DateTime]::UtcNow.ToString('o')
    Host = [Environment]::OSVersion.VersionString
    PowerShell = $PSVersionTable.PSVersion.ToString()
    Revision = $revision; Basis = $basis; Branch = $branch; ExpectedSha256 = $hash
    ActualSha256 = $null; Output = $run; Preparation = 'NOT RUN'; Configure = 'NOT RUN'
    ConfigureExitCode = $null; Native = 'NOT RUN'; Error = $null; Results = @($rows)
}
$exitCode = 0
try {
    $git = (Get-Command git -CommandType Application | Select-Object -First 1).Source
    if (!$PrepareOnly) {
        if (!$onWindows) { throw 'Native mode requires Windows. Use -PrepareOnly for checkout verification.' }
        $drive = New-Object IO.DriveInfo ([IO.Path]::GetPathRoot($run))
        if ($drive.DriveType -ne [IO.DriveType]::Fixed -or $drive.DriveFormat -ne 'NTFS') {
            throw 'OutputRoot must be on local fixed NTFS'
        }
        for ($parent = Get-Item -LiteralPath $run; $null -ne $parent; $parent = $parent.Parent) {
            if ($parent.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Output path crosses a reparse point' }
        }
    }
    $summary.Preparation = 'FAIL'
    $result = Invoke-Logged $git @('clone', '--single-branch', '--branch', $branch,
        '--config', 'core.autocrlf=false', '--config', ('core.hooksPath=' + (Join-Path $run 'no-hooks')),
        'https://github.com/cookie667-gh/synctoy-ng.git', $repo) $run 'clone'
    Assert-Exit $result 'git clone'
    # The branch may advance. Detach first only after auditing its complete checkout.
    $result = Invoke-Logged $git @('rev-parse', "refs/remotes/origin/$branch") $repo 'remote-head'
    Assert-Exit $result 'resolve remote branch'
    Assert-Checkout ([IO.File]::ReadAllText($result.Out).Trim())
    $result = Invoke-Logged $git @('checkout', '--detach', $revision) $repo 'checkout-artifacts'
    Assert-Exit $result 'checkout artifact commit'
    Assert-Checkout $revision
    $result = Invoke-Logged $git @('merge-base', '--is-ancestor', $basis, $revision) $repo 'ancestry'
    Assert-Exit $result 'verify basis ancestry'
    Assert-Checkout $revision
    $result = Invoke-Logged $git @('cat-file', 'blob', "${revision}:artifacts/2p.7/v2/restart-probe.patch") $repo 'extract-patch'
    Assert-Exit $result 'extract patch blob'
    Assert-Checkout $revision
    $patch = Join-Path $run 'restart-probe.patch'
    [IO.File]::Copy($result.Out, $patch)
    $summary.ActualSha256 = (Get-FileHash -LiteralPath $patch -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($summary.ActualSha256 -cne $hash) { throw 'Patch SHA-256 mismatch' }
    $result = Invoke-Logged $git @('checkout', '--detach', $basis) $repo 'checkout-basis'
    Assert-Exit $result 'checkout patch basis'
    Assert-Checkout $basis
    $result = Invoke-Logged $git @('apply', '--check', '--whitespace=error', $patch) $repo 'check-patch'
    Assert-Exit $result 'git apply --check'
    Assert-Checkout $basis
    $result = Invoke-Logged $git @('apply', '--whitespace=error', $patch) $repo 'apply-patch'
    Assert-Exit $result 'git apply'
    Assert-Checkout $basis " M $probe"
    $summary.Preparation = 'PASS'

    if (!$PrepareOnly) {
        $summary.Native = 'FAIL'
        $cmake = (Get-Command cmake -CommandType Application | Select-Object -First 1).Source
        $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
        $vs = Invoke-Logged $vswhere @('-latest', '-products', '*', '-requires',
            'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationVersion') $run 'visual-studio'
        Assert-Exit $vs 'vswhere'
        $generator = switch -Regex ([IO.File]::ReadAllText($vs.Out).Trim()) {
            '^18\.' { 'Visual Studio 18 2026' }
            '^17\.' { 'Visual Studio 17 2022' }
            '^16\.' { 'Visual Studio 16 2019' }
            default { throw 'No supported Visual Studio with MSVC x64 detected' }
        }
        $version = Invoke-Logged $cmake @('--version') $run 'cmake-version'
        Assert-Exit $version 'cmake version'
        $build = Join-Path $run 'build'
        $result = Invoke-Logged $cmake @('-S', (Join-Path $repo 'artifacts/2n.6/v1'), '-B', $build,
            '-G', $generator, '-A', 'x64') $run 'configure'
        $summary.ConfigureExitCode = $result.Code
        $summary.Configure = if ($result.Code -eq 0) { 'PASS' } else { 'FAIL' }
        Assert-Exit $result 'CMake configure'
        foreach ($cfg in $configs) {
            $row = $rows | Where-Object { $_.Configuration -eq $cfg -and $_.Check -eq 'build' }
            $row.Status = 'FAIL'
            $result = Invoke-Logged $cmake @('--build', $build, '--config', $cfg) $run "$cfg-build"
            $row.ExitCode = $result.Code
            if ($result.Code -ne 0) { $row.Detail = $result.Err; continue }
            $row.Status = 'PASS'
            $exe = Join-Path $build "$cfg/ntfs_lock_probe.exe"
            foreach ($case in $cases) {
                $row = $rows | Where-Object { $_.Configuration -eq $cfg -and $_.Check -eq $case }
                $row.Status = 'FAIL'
                $testRoot = Join-Path $run "$cfg/$case"
                [void][IO.Directory]::CreateDirectory($testRoot)
                try {
                    $result = Invoke-Logged $exe @('--run', $testRoot, $case) $run "$cfg-$case"
                    $row.ExitCode = $result.Code
                    $reportPath = @(Get-ChildItem -LiteralPath $testRoot -Directory -Filter 'ntfs-probe-*' |
                        ForEach-Object { Join-Path $_.FullName 'results.json' })
                    if ($reportPath.Count -ne 1) { throw 'Expected exactly one probe run' }
                    $row.Detail = $reportPath[0]
                    $report = Get-Content -LiteralPath $row.Detail -Raw | ConvertFrom-Json
                    $final = @($report.events | Where-Object { $_.actor -eq 'controller' -and $_.operation -eq 'case_result' })
                    if ($result.Code -eq 0 -and $report.filesystem -ceq 'NTFS' -and $final.Count -eq 1 -and
                        $final[0].test_id -ceq $case -and $final[0].completed -eq $true) {
                        $row.Status = 'PASS'
                    }
                } catch { $row.Detail = $_.Exception.Message }
            }
        }
        if (@($rows | Where-Object Status -ne 'PASS').Count -eq 0) { $summary.Native = 'PASS' }
        else { $exitCode = 1 }
        Assert-Checkout $basis " M $probe"
    }
} catch {
    $summary.Error = $_.Exception.Message
    [Console]::Error.WriteLine($summary.Error)
    $exitCode = 1
} finally {
    $summary.FinishedUtc = [DateTime]::UtcNow.ToString('o')
    $summary.ExitCode = $exitCode
    $summary | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'summary.json') -Encoding UTF8
    $rows | Format-Table -AutoSize | Out-String | Write-Host
    Write-Host "Preparation $($summary.Preparation); configure $($summary.Configure); native $($summary.Native)"
    Write-Host "Summary: $(Join-Path $run 'summary.json')"
}
exit $exitCode
