#requires -Version 5.1
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Anchor,
    [Parameter(Mandatory)][pscredential]$Peer,
    [string]$Generator = 'Visual Studio 17 2022'
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT) { throw 'Native Windows required' }
$authority = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal $authority
if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Use unelevated test accounts' }
$owner = $authority.User
$peerSid = ([Security.Principal.NTAccount]$Peer.UserName).Translate([Security.Principal.SecurityIdentifier])
if ($peerSid -eq $owner) { throw 'Authority and peer must use distinct accounts' }
$anchorItem = Get-Item -LiteralPath $Anchor
$Anchor = $anchorItem.FullName
$volume = New-Object IO.DriveInfo ([IO.Path]::GetPathRoot($Anchor))
if (!$anchorItem.PSIsContainer -or $volume.DriveType -ne 'Fixed' -or $volume.DriveFormat -ne 'NTFS' -or
    $anchorItem.Parent.FullName -ne $volume.RootDirectory.FullName) {
    throw 'Anchor must be a dedicated direct child of a fixed NTFS volume root'
}
for ($item = $anchorItem; $null -ne $item; $item = $item.Parent) {
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Reparse point in anchor path' }
}
$anchorAcl = Get-Acl -LiteralPath $Anchor
$adminSid = New-Object Security.Principal.SecurityIdentifier 'S-1-5-32-544'
if (!$anchorAcl.AreAccessRulesProtected -or $anchorAcl.GetOwner([Security.Principal.SecurityIdentifier]) -ne $adminSid) {
    throw 'Provision the protected, Administrators-owned NTFS anchor as documented'
}

$key = '2p7-v5-' + [guid]::NewGuid().ToString('N')
$output = Join-Path $env:LOCALAPPDATA $key
[void][IO.Directory]::CreateDirectory($output)
Write-Host "Results: $output"
$configs = @('Debug', 'Release')
$cases = @('build', 'exclusive-replace', 'foreign-id', 'kill-before', 'kill-after',
    'prior-handle-mapping', 'hardlink-rejected', 'reparse-rejected')
$rows = foreach ($cfg in $configs) {
    foreach ($case in $cases) { [pscustomobject]@{ configuration=$cfg; case=$case; status='NOT RUN'; detail='' } }
}
$report = [ordered]@{
    OS=[Environment]::OSVersion.VersionString; PowerShell=$PSVersionTable.PSVersion.ToString()
    StartedUtc=[DateTime]::UtcNow.ToString('o'); generator=$Generator; filesystem='NTFS'
    authoritySid=$owner.Value; peerSid=$peerSid.Value; configure='NOT RUN'; error=$null; results=@($rows)
}
$script:children = @()
$script:steps = 0

function New-FixtureDirectory([string]$Path, [string]$PeerRights) {
    $acl = New-Object Security.AccessControl.DirectorySecurity
    $acl.SetAccessRuleProtection($true, $false)
    $acl.SetOwner($owner)
    foreach ($pair in @(@($owner,'FullControl'), @($peerSid,$PeerRights))) {
        $rule = New-Object Security.AccessControl.FileSystemAccessRule(
            $pair[0], $pair[1], 'ContainerInherit,ObjectInherit', 'None', 'Allow')
        $acl.AddAccessRule($rule)
    }
    [void][IO.Directory]::CreateDirectory($Path, $acl)
    (Get-Acl -LiteralPath $Path).Sddl | Add-Content -LiteralPath (Join-Path $output 'acl.txt')
}

function Start-Logged([string]$File, [string[]]$Arguments, [string]$Label, [switch]$AsPeer) {
    $script:steps++
    $prefix = Join-Path $output ('{0:d3}-{1}' -f $script:steps, $Label)
    $escaped = ($Arguments | ForEach-Object { '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' }) -join ' '
    "$File $escaped" | Set-Content -LiteralPath "$prefix.command"
    $start = @{
        FilePath=$File; ArgumentList=$escaped; WorkingDirectory=(Split-Path -Parent $File)
        RedirectStandardOutput="$prefix.stdout"; RedirectStandardError="$prefix.stderr"; PassThru=$true
    }
    if ($AsPeer) { $start.Credential = $Peer }
    $process = Start-Process @start
    $job = [pscustomobject]@{ Process=$process; Prefix=$prefix }
    $script:children += $job
    $job
}

function Stop-Logged($Job) {
    if (!$Job.Process.HasExited) { $Job.Process.Kill(); $Job.Process.WaitForExit() }
    "killed-or-exited=$($Job.Process.ExitCode)" | Add-Content -LiteralPath "$($Job.Prefix).command"
}

function Complete-Logged($Job, [int]$Expected = 0, [int]$Limit = 90000) {
    if (!$Job.Process.WaitForExit($Limit)) { Stop-Logged $Job; throw "Timeout: $($Job.Prefix)" }
    $code = $Job.Process.ExitCode
    "exit=$code" | Add-Content -LiteralPath "$($Job.Prefix).command"
    if ($code -ne $Expected) { throw "Expected exit $Expected, got ${code}: $($Job.Prefix)" }
}

function Wait-Marker($Job, [string]$Marker) {
    for ($i=0; $i -lt 600; $i++) {
        if (Select-String -LiteralPath "$($Job.Prefix).stdout" -Pattern "^$Marker$" -Quiet) { return }
        if ($Job.Process.HasExited) { throw "Exited before ${Marker}: $($Job.Prefix)" }
        Start-Sleep -Milliseconds 50
    }
    throw "Timeout before ${Marker}: $($Job.Prefix)"
}

function Read-Id($Job, [string]$Label) {
    $match = @(Select-String -LiteralPath "$($Job.Prefix).stdout" -Pattern "^$Label=([0-9a-f]+:[0-9a-f]{32})$")
    if ($match.Count -ne 1) { throw "Expected one ID for ${Label}: $($Job.Prefix)" }
    $match[0].Matches[0].Groups[1].Value
}

function Start-Probe([string]$Role, [switch]$AsPeer) {
    $sid = if ($AsPeer) { $peerSid.Value } else { $owner.Value }
    Start-Logged $exe @($Role,$fixture,$sid,$scratch) "$cfg-$case-$Role" -AsPeer:$AsPeer
}

function Signal-Go { [IO.File]::WriteAllText((Join-Path $fixture 'go'), '') }

function Assert-Files([string]$ExpectedTarget, [string]$ExpectedBackup) {
    if ([IO.File]::ReadAllText($target) -cne $ExpectedTarget -or
        [IO.File]::ReadAllText($backup) -cne $ExpectedBackup) { throw 'Unexpected target or backup content' }
    Get-FileHash -LiteralPath @($target,$backup) -Algorithm SHA256 |
        Format-List | Out-String | Add-Content -LiteralPath (Join-Path $output "$cfg-$case-content.txt")
}

$exitCode = 1
try {
    $cmake = (Get-Command cmake.exe -CommandType Application | Select-Object -First 1).Source
    $build = Join-Path $output 'build'
    $report.configure = 'FAIL'
    Complete-Logged (Start-Logged $cmake @('-S',$PSScriptRoot,'-B',$build,'-G',$Generator,'-A','x64') 'configure') -Limit 240000
    $report.configure = 'PASS'
    $root = Join-Path $Anchor $key
    New-FixtureDirectory $root 'ReadAndExecute'
    foreach ($cfg in $configs) {
        foreach ($case in $cases) {
            $row = $rows | Where-Object { $_.configuration -eq $cfg -and $_.case -eq $case }
            if ($case -ne 'build' -and !$exe) { continue }
            $row.status = 'FAIL'
            $script:children = @()
            try {
                if ($case -eq 'build') {
                    $exe = $null
                    Complete-Logged (Start-Logged $cmake @('--build',$build,'--config',$cfg) "$cfg-build") -Limit 240000
                    $exe = Join-Path $root "$cfg.exe"
                    [IO.File]::Copy((Join-Path $build "$cfg/ntfs_authority_probe.exe"), $exe)
                    Get-FileHash -LiteralPath $exe | Format-List | Out-String |
                        Add-Content -LiteralPath (Join-Path $output 'binaries.txt')
                    $row.status = 'PASS'
                    continue
                }
                $fixture = Join-Path $root "$cfg-$case"
                $scratch = Join-Path $root "$cfg-$case-peer"
                New-FixtureDirectory $fixture 'ReadAndExecute'
                New-FixtureDirectory $scratch 'Modify'
                $target = Join-Path $fixture 'target'
                $backup = Join-Path $fixture 'backup'
                $stage = Join-Path $fixture 'stage'
                [IO.File]::WriteAllText($target, 'original')
                [IO.File]::WriteAllText($backup, 'original')
                [IO.File]::WriteAllText($stage, 'replacement')
                [IO.File]::WriteAllText((Join-Path $scratch 'foreign'), 'original')
                if ($case -eq 'exclusive-replace') {
                    $replace = Start-Probe replace
                    Wait-Marker $replace READY
                    $adversary = Start-Probe peer -AsPeer
                    Complete-Logged $adversary
                    if ((Read-Id $adversary FOREIGN) -eq (Read-Id $replace OLD) -or
                        (Read-Id $adversary OBSERVED) -ne (Read-Id $replace OLD)) { throw 'Invalid competitor fixture' }
                    Assert-Files 'original' 'original'
                    $reader = Start-Probe reader -AsPeer
                    Wait-Marker $reader READY
                    $race = Start-Probe race -AsPeer
                    Wait-Marker $race READY
                    Signal-Go
                    Complete-Logged $replace
                    Complete-Logged $reader
                    Complete-Logged $race
                    if ((Read-Id $reader READER_OLD) -ne (Read-Id $replace OLD) -or
                        (Read-Id $reader READER_NEW) -ne (Read-Id $replace STAGE)) { throw 'Unexpected reader IDs' }
                    Assert-Files 'replacement' 'original'
                } elseif ($case -eq 'foreign-id') {
                    $replace = Start-Probe reject
                    Wait-Marker $replace READY
                    [IO.File]::WriteAllText((Join-Path $fixture 'incoming'), 'original')
                    $inject = Start-Probe inject
                    Complete-Logged $inject
                    if ((Read-Id $inject INSTALLED) -eq (Read-Id $replace OLD)) { throw 'Foreign ID not distinct' }
                    Signal-Go
                    Complete-Logged $replace
                    if (!(Select-String -LiteralPath "$($replace.Prefix).stdout" -Pattern '^IDENTITY_CONFLICT$' -Quiet)) {
                        throw 'Expected identity rejection'
                    }
                    $verify = Start-Probe inspect
                    Complete-Logged $verify
                    if ((Read-Id $verify TARGET) -ne (Read-Id $inject INSTALLED) -or
                        [IO.File]::ReadAllText($stage) -cne 'replacement') { throw 'Foreign target or stage changed' }
                    Assert-Files 'original' 'original'
                } elseif ($case -in @('kill-before','kill-after')) {
                    $replace = Start-Probe hold-after
                    Wait-Marker $replace READY
                    if ($case -eq 'kill-after') {
                        Signal-Go
                        Wait-Marker $replace AFTER
                    }
                    if ($replace.Process.HasExited) { throw 'Worker already exited' }
                    Stop-Logged $replace
                    $reader = Start-Probe reader -AsPeer
                    Wait-Marker $reader READY
                    if ($reader.Process.HasExited) { throw 'Reader already exited' }
                    Stop-Logged $reader
                    $verify = Start-Probe inspect
                    Complete-Logged $verify
                    if ($case -eq 'kill-after') {
                        if ((Read-Id $verify TARGET) -ne (Read-Id $replace STAGE)) { throw 'Wrong installed ID' }
                        if (Test-Path -LiteralPath $stage) { throw 'Stage name survived installation' }
                        Assert-Files 'replacement' 'original'
                    } else {
                        if ((Read-Id $verify TARGET) -ne (Read-Id $replace OLD)) { throw 'Original ID changed' }
                        if ([IO.File]::ReadAllText($stage) -cne 'replacement') { throw 'Stage changed' }
                        Assert-Files 'original' 'original'
                    }
                } elseif ($case -eq 'prior-handle-mapping') {
                    $originalAcl = Get-Acl -LiteralPath $target
                    $acl = Get-Acl -LiteralPath $target
                    $rule = New-Object Security.AccessControl.FileSystemAccessRule($peerSid,'Write','Allow')
                    $acl.AddAccessRule($rule)
                    Set-Acl -LiteralPath $target -AclObject $acl
                    $map = Start-Probe map -AsPeer
                    Wait-Marker $map READY
                    Set-Acl -LiteralPath $target -AclObject $originalAcl
                    Signal-Go
                    Complete-Logged $map
                    Assert-Files 'XYiginal' 'original'
                } else {
                    if ($case -eq 'hardlink-rejected') {
                        New-Item -ItemType HardLink -Path (Join-Path $fixture 'alias') -Target $target | Out-Null
                    } else {
                        [IO.File]::Move($target, (Join-Path $fixture 'regular'))
                        New-Item -ItemType Junction -Path $target -Target $scratch | Out-Null
                    }
                    $verify = Start-Probe inspect
                    Complete-Logged $verify -Expected 1
                    if (!(Select-String -LiteralPath "$($verify.Prefix).stderr" -Pattern '^unexpected object or alias win32=13$' -Quiet)) {
                        throw 'Guard did not report the expected rejection'
                    }
                }
                $row.status = 'PASS'
            } catch {
                $row.detail = $_.Exception.Message
                Write-Warning "$cfg/$case $($row.detail)"
            } finally {
                foreach ($job in $script:children) { if (!$job.Process.HasExited) { Stop-Logged $job } }
            }
        }
    }
    if (@($rows | Where-Object status -ne 'PASS').Count -eq 0) { $exitCode = 0 }
} catch {
    $report.error = $_.Exception.Message
    Write-Warning $report.error
} finally {
    foreach ($job in $script:children) { if (!$job.Process.HasExited) { Stop-Logged $job } }
    $report.counts = [ordered]@{}
    foreach ($state in @('PASS','FAIL','SKIP','NOT RUN')) {
        $report.counts[$state] = @($rows | Where-Object status -eq $state).Count
    }
    $report.exitCode = $exitCode
    $report.finishedUtc = [DateTime]::UtcNow.ToString('o')
    $report | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $output 'summary.json') -Encoding UTF8
    Get-ChildItem -LiteralPath $output -File |
        Where-Object Name -ne 'SHA256SUMS.txt' |
        Sort-Object Name | ForEach-Object {
            $hash = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
            "$hash  $($_.Name)"
        } | Set-Content -LiteralPath (Join-Path $output 'SHA256SUMS.txt') -Encoding ASCII
    $rows | Format-Table -AutoSize | Out-Host
    Write-Host "Summary: $(Join-Path $output 'summary.json')"
}
exit $exitCode
