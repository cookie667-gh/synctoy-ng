param([string]$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '../../..')).Path)

$ErrorActionPreference = 'Stop'
if ([Environment]::OSVersion.Platform -ne 'Win32NT') { throw 'Native Windows is required.' }
$RepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path

function Assert-LocalNtfs([string]$Path) {
    $directory = Get-Item -LiteralPath $Path
    $drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($directory.FullName))
    if ($drive.DriveType -ne 'Fixed' -or $drive.DriveFormat -ne 'NTFS') {
        throw "Expected a fixed local NTFS volume: $Path"
    }
    while ($null -ne $directory) {
        if ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Cannot certify local NTFS through a reparse point: $($directory.FullName)"
        }
        $directory = $directory.Parent
    }
    return $drive.Name
}

[void](Assert-LocalNtfs $env:LOCALAPPDATA)
[void](Assert-LocalNtfs $RepoRoot)
$root = Join-Path $env:LOCALAPPDATA ('synctoy-ng-builds/2p4-' + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ') + '-' + [guid]::NewGuid().ToString('N'))
$logs = (New-Item -ItemType Directory -Path (Join-Path $root 'logs')).FullName
Write-Output "Run directory: $root"

function Invoke-Recorded {
    param([string]$Label, [string]$Program, [string[]]$Arguments)
    $argumentsQuoted = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    Add-Content -LiteralPath (Join-Path $logs 'commands.txt') -Value "$([DateTime]::UtcNow.ToString('o')) $Label $Program $argumentsQuoted"
    $process = Start-Process -FilePath $Program -ArgumentList $argumentsQuoted -NoNewWindow -Wait -PassThru -RedirectStandardOutput (Join-Path $logs "$Label.stdout.log") -RedirectStandardError (Join-Path $logs "$Label.stderr.log")
    Add-Content -LiteralPath (Join-Path $logs 'exit-codes.txt') -Value "$([DateTime]::UtcNow.ToString('o')) $Label $($process.ExitCode)"
    return $process.ExitCode
}

$os = Get-CimInstance Win32_OperatingSystem | Select-Object Caption, Version, BuildNumber, OSArchitecture
$processors = @(Get-CimInstance Win32_Processor)
$os | Out-File (Join-Path $logs 'environment.txt')
if ($processors.Count -eq 0 -or @($processors | Where-Object { $_.Architecture -ne 9 }).Count -ne 0) {
    throw 'The target host must have native AMD64 architecture.'
}
$rootVolume = Assert-LocalNtfs $root
Add-Content -LiteralPath (Join-Path $logs 'environment.txt') -Value "Run directory: $root; volume: $rootVolume; local fixed NTFS"

# Hash the contents tested. Normalize CRLF so Git checkout settings do not
# obscure a source change.
$git = (Get-Command git.exe -CommandType Application).Source
$branch = & $git -C $RepoRoot branch --show-current
if ($LASTEXITCODE -ne 0 -or $branch -ne 'codex/2c1-unc-smb-tests') { throw 'Wrong checkout branch.' }
$head = & $git -C $RepoRoot rev-parse HEAD
if ($LASTEXITCODE -ne 0) { throw 'Cannot determine checkout revision.' }
$changes = & $git -C $RepoRoot status --porcelain
if ($LASTEXITCODE -ne 0 -or $changes) { throw 'Use an isolated clean checkout.' }
$sourceCommit = '67247bb11b76b8dbaebeb9f02bfd869f2e6a4f96'
& $git -C $RepoRoot merge-base --is-ancestor $sourceCommit HEAD
if ($LASTEXITCODE -ne 0) { throw 'The integrated Stage A commit is missing from this checkout.' }
& $git -C $RepoRoot diff --exit-code $sourceCommit HEAD -- CMakeLists.txt include src tests
if ($LASTEXITCODE -ne 0) { throw 'Committed source differs from the integrated Stage A input.' }
Add-Content -LiteralPath (Join-Path $logs 'environment.txt') -Value "Branch: $branch; HEAD: $head; source: $sourceCommit"

$manifestPath = Join-Path $RepoRoot 'artifacts/2p.1/v1/source-sha256.json'
# Git may check out text files with CRLF. Normalize it like the source inputs.
$utf8 = [Text.UTF8Encoding]::new($false, $true)
$manifestText = $utf8.GetString([IO.File]::ReadAllBytes($manifestPath)).Replace("`r`n", "`n")
$manifest = $manifestText | ConvertFrom-Json
$sha = [Security.Cryptography.SHA256]::Create()
try {
    $manifestHash = ([BitConverter]::ToString($sha.ComputeHash($utf8.GetBytes($manifestText)))).Replace('-', '').ToLowerInvariant()
    if ($manifestHash -cne 'bdb0570bbae75150922c79663044307837f28d31c0b827e85d67c637417a80ac') { throw 'The source manifest differs from the published verification manifest.' }
    if (@($manifest.PSObject.Properties).Count -ne 29) { throw 'Expected exactly 29 source inputs.' }
    foreach ($entry in $manifest.PSObject.Properties) {
        $path = Join-Path $RepoRoot $entry.Name
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Stage A source missing: $($entry.Name)" }
        $bytes = [IO.File]::ReadAllBytes($path)
        $normalized = $utf8.GetBytes($utf8.GetString($bytes).Replace("`r`n", "`n"))
        $actual = ([BitConverter]::ToString($sha.ComputeHash($normalized))).Replace('-', '').ToLowerInvariant()
        Add-Content -LiteralPath (Join-Path $logs 'source-hashes.txt') -Value "$actual $($entry.Name)"
        if ($actual -cne $entry.Value) { throw "Source differs from the Stage A verification manifest: $($entry.Name)" }
    }
} finally { $sha.Dispose() }

$cmake = (Get-Command cmake.exe -CommandType Application).Source
$ctest = (Get-Command ctest.exe -CommandType Application).Source
foreach ($tool in @(@{Name='cmake'; Path=$cmake}, @{Name='ctest'; Path=$ctest})) {
    if ((Invoke-Recorded "$($tool.Name)-version" $tool.Path @('--version')) -ne 0) {
        throw "Cannot determine $($tool.Name) version."
    }
}
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) { throw 'vswhere was not found. Visual Studio was not modified.' }
if ((Invoke-Recorded 'vswhere' $vswhere @('-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-format', 'json', '-utf8')) -ne 0) {
    throw 'Visual Studio discovery failed.'
}
if ((Invoke-Recorded 'cmake-capabilities' $cmake @('-E', 'capabilities')) -ne 0) {
    throw 'CMake generator discovery failed.'
}
$installed = Get-Content -LiteralPath (Join-Path $logs 'vswhere.stdout.log') -Encoding UTF8 -Raw | ConvertFrom-Json
$supported = (Get-Content -LiteralPath (Join-Path $logs 'cmake-capabilities.stdout.log') -Raw | ConvertFrom-Json).generators.name
$lookup = @{18='Visual Studio 18 2026'; 17='Visual Studio 17 2022'; 16='Visual Studio 16 2019'}
$choice = $installed | Sort-Object { [version]$_.installationVersion } -Descending | Where-Object {
    $lookup[([version]$_.installationVersion).Major] -in $supported
} | Select-Object -First 1
if ($null -eq $choice) { throw 'No installed MSVC x64 toolchain has a matching CMake generator.' }
$generator = $lookup[([version]$choice.installationVersion).Major]
Add-Content -LiteralPath (Join-Path $logs 'environment.txt') -Value "Visual Studio: $($choice.installationVersion); generator: $generator"

$oldTemp = $env:TEMP
$oldTmp = $env:TMP
$oldUnc = $env:SYNCTOY_TEST_UNC_STORE_ROOT
try {
    Remove-Item Env:SYNCTOY_TEST_UNC_STORE_ROOT -ErrorAction SilentlyContinue
    foreach ($config in 'Debug', 'Release') {
        $build = (New-Item -ItemType Directory -Path (Join-Path $root "build-$config")).FullName
        $env:TEMP = (New-Item -ItemType Directory -Path (Join-Path $root "fixtures-$config")).FullName
        $env:TMP = $env:TEMP
        Add-Content -LiteralPath (Join-Path $logs 'environment.txt') -Value "$config build: $build; volume: $(Assert-LocalNtfs $build); temp: $env:TEMP; volume: $(Assert-LocalNtfs $env:TEMP)"
        $code = Invoke-Recorded "configure-$config" $cmake @(
            '-S', $RepoRoot, '-B', $build, '-G', $generator, '-A', 'x64',
            "-DCMAKE_GENERATOR_INSTANCE=$($choice.installationPath)", '-DBUILD_TESTING=ON')
        if ($code -ne 0) { throw "$config configuration failed ($code). See $logs" }
        $system = Get-ChildItem (Join-Path $build 'CMakeFiles') -Recurse -Filter CMakeSystem.cmake | Select-Object -First 1
        $compiler = Get-ChildItem (Join-Path $build 'CMakeFiles') -Recurse -Filter CMakeCXXCompiler.cmake | Select-Object -First 1
        if ($null -eq $system -or $null -eq $compiler) { throw 'Missing CMake environment evidence.' }
        $systemText = Get-Content -LiteralPath $system.FullName -Raw
        $compilerText = Get-Content -LiteralPath $compiler.FullName -Raw
        if ($systemText -notmatch 'set\(CMAKE_CROSSCOMPILING "FALSE"\)' -or
            $compilerText -notmatch 'set\(CMAKE_CXX_COMPILER_ID "MSVC"\)' -or
            $compilerText -notmatch 'set\((MSVC_CXX_ARCHITECTURE_ID|CMAKE_CXX_COMPILER_ARCHITECTURE_ID) "?x64"?\)') {
            throw 'CMake did not confirm a native MSVC x64 configuration.'
        }
        Get-Content -LiteralPath $compiler.FullName | Where-Object {
            $_ -match '^set\((CMAKE_CXX_COMPILER(_ID|_VERSION)?|MSVC_CXX_ARCHITECTURE_ID|CMAKE_CXX_COMPILER_ARCHITECTURE_ID) "?'
        } | Add-Content -LiteralPath (Join-Path $logs 'environment.txt')
        $code = Invoke-Recorded "build-$config" $cmake @('--build', $build, '--config', $config)
        if ($code -ne 0) { throw "$config build failed ($code). See $logs" }
        $common = @('--test-dir', $build, '-C', $config, '-V', '--output-on-failure', '--no-tests=error', '--stop-on-failure')
        foreach ($case in @(
            @{ Label = 'A'; Suite = 'ntfs_replacement_regression_tests'; Marker = 'PASS: Stage A foreign same-content target' },
            @{ Label = 'B'; Suite = 'sync_cli_tests'; Marker = 'PASS: Stage A crash after flush' })) {
            $name = "$config-$($case.Label)"
            $code = Invoke-Recorded $name $ctest ($common + @('-R', "^$($case.Suite)$", '--output-junit', (Join-Path $logs "$name.xml")))
            $marker = Select-String -LiteralPath (Join-Path $logs "$name.stdout.log") -SimpleMatch $case.Marker -Quiet
            Add-Content -LiteralPath (Join-Path $logs 'decisions.txt') -Value "$name CTestExit=$code AcceptanceMarker=$marker"
            if ($code -ne 0 -or -not $marker) { throw "$name acceptance failed or did not reach its checkpoint. See $logs" }
        }
        $junit = Join-Path $logs "$config-all-local.xml"
        $code = Invoke-Recorded "ctest-$config" $ctest ($common + @('-E', '^snapshot_store_unc_tests$', '--output-junit', $junit))
        if ($code -ne 0) { throw "$config full local CTest run failed ($code). See $logs" }
        $report = [xml](Get-Content -LiteralPath $junit -Raw)
        $expected = @(
            'directory_scanner_tests', 'execution_journal_tests', 'ntfs_replacement_regression_tests',
            'preview_cli_tests', 'snapshot_store_tests', 'snapshot_tests', 'sync_cli_tests', 'sync_preview_tests')
        $cases = @($report.SelectNodes('//testcase'))
        if ($cases.Count -ne $expected.Count) { throw "$config did not report all eight local suites. See $junit" }
        $unexpected = @(Compare-Object $expected @($cases | ForEach-Object { $_.GetAttribute('name') }))
        if ($unexpected.Count -ne 0 -or
            $report.SelectNodes('//testcase/skipped | //testcase/failure | //testcase/error').Count -ne 0) {
            throw "$config did not pass all eight expected local suites. See $junit"
        }
        Add-Content -LiteralPath (Join-Path $logs 'decisions.txt') -Value "$config all local suites: 8/8; UNC excluded"
    }
} catch {
    $_ | Out-String | Add-Content -LiteralPath (Join-Path $logs 'failure.txt')
    throw
} finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
    $env:SYNCTOY_TEST_UNC_STORE_ROOT = $oldUnc
}
Write-Output "Debug and Release local NTFS verification completed. Logs: $logs"
