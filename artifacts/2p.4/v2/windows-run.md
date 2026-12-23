# Native Abnahme der lokalen Korrektur

Die Befehle setzen voraus, dass die drei lokalen Änderungen aus der Cloud vorliegen und auf dem bestehenden Windows-Checkout angewendet wurden. Die GitHub-Dokumentation enthält keinen Quellpatch. Der Launcher aus v1 erwartet die unveränderten Quellprüfsummen und eignet sich deshalb nicht für diesen gezielt geänderten Arbeitsstand.

In einer Windows-PowerShell mit dem vorhandenen MSVC-x64-Toolchain ausführen. Für Visual Studio 2026 wird der passende CMake-Generator unten verwendet. Die Shell sollte auf echtem Windows x64 laufen. Bei einer anderen vorhandenen Visual-Studio-Version den passenden Generator auswählen. Keine Installation für den Testlauf.

```powershell
$src = (Get-Location).Path   # Im geprüften Windows-Checkout ausführen.
git status --short --branch
git diff --check
if ($LASTEXITCODE -ne 0) { throw 'Quellstand prüfen.' }
if ([Environment]::OSVersion.Platform -ne 'Win32NT' -or
    @(Get-CimInstance Win32_Processor | Where-Object Architecture -ne 9).Count -ne 0) {
    throw 'Natives Windows x64 erforderlich.'
}
$base = Get-Item -LiteralPath $env:LOCALAPPDATA
$drive = [IO.DriveInfo]::new($base.Root.FullName)
if ($drive.DriveType -ne 'Fixed' -or $drive.DriveFormat -ne 'NTFS') {
    throw 'LOCALAPPDATA muss auf einem festen lokalen NTFS-Volume liegen.'
}
for ($directory = $base; $null -ne $directory; $directory = $directory.Parent) {
    if ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw 'Reparse Point im Testpfad.'
    }
}
$run = Join-Path $base.FullName ('synctoy-ng-builds\2p4-v2-' + [guid]::NewGuid().ToString('N'))
$logs = (New-Item -ItemType Directory -Path (Join-Path $run 'logs')).FullName
Start-Transcript -Path (Join-Path $logs 'session.txt')
$oldTemp, $oldTmp, $oldUnc = $env:TEMP, $env:TMP, $env:SYNCTOY_TEST_UNC_STORE_ROOT
try {
    Remove-Item Env:SYNCTOY_TEST_UNC_STORE_ROOT -ErrorAction SilentlyContinue
    Get-CimInstance Win32_OperatingSystem | Select-Object Caption, Version, BuildNumber, OSArchitecture
    git rev-parse HEAD
    git status --short --branch
    cmake --version
    ctest --version
    foreach ($config in 'Debug', 'Release') {
        $build = Join-Path $run "build-$config"
        $env:TEMP = (New-Item -ItemType Directory -Path (Join-Path $run "fixtures-$config")).FullName
        $env:TMP = $env:TEMP

        cmake -S $src -B $build -G 'Visual Studio 18 2026' -A x64 -DBUILD_TESTING=ON
        if ($LASTEXITCODE -ne 0) { throw "$config Configure: $LASTEXITCODE" }
        $compiler = Get-ChildItem (Join-Path $build 'CMakeFiles') -Recurse -Filter CMakeCXXCompiler.cmake |
            Select-Object -First 1
        $system = Get-ChildItem (Join-Path $build 'CMakeFiles') -Recurse -Filter CMakeSystem.cmake |
            Select-Object -First 1
        $compilerText = Get-Content -LiteralPath $compiler.FullName -Raw
        $systemText = Get-Content -LiteralPath $system.FullName -Raw
        if ($systemText -notmatch 'set\(CMAKE_CROSSCOMPILING "FALSE"\)' -or
            $compilerText -notmatch 'set\(CMAKE_CXX_COMPILER_ID "MSVC"\)' -or
            $compilerText -notmatch 'set\((MSVC_CXX_ARCHITECTURE_ID|CMAKE_CXX_COMPILER_ARCHITECTURE_ID) "?x64"?\)') {
            throw 'CMake meldet keine native MSVC-x64-Konfiguration.'
        }
        $compilerText -split "`r?`n" | Select-String 'CXX_COMPILER_VERSION|ARCHITECTURE_ID'
        cmake --build $build --config $config
        if ($LASTEXITCODE -ne 0) { throw "$config Build: $LASTEXITCODE" }

        & (Join-Path $build "$config\synctoy-execution-journal-tests.exe") --ntfs-coordinator-security
        if ($LASTEXITCODE -ne 0) { throw "$config Sicherheitsregression: $LASTEXITCODE" }

        $test = @('--test-dir', $build, '-C', $config, '-V', '--output-on-failure', '--no-tests=error', '--stop-on-failure')
        $logA = Join-Path $logs "$config-A.txt"
        ctest @test -R '^ntfs_replacement_regression_tests$' --output-junit (Join-Path $logs "$config-A.xml") 2>&1 |
            Tee-Object -FilePath $logA
        if ($LASTEXITCODE -ne 0 -or -not (Select-String -LiteralPath $logA -SimpleMatch 'PASS: Stage A foreign same-content target' -Quiet)) {
            throw "$config Test A failed or did not reach its checkpoint."
        }
        $logB = Join-Path $logs "$config-B.txt"
        ctest @test -R '^sync_cli_tests$' --output-junit (Join-Path $logs "$config-B.xml") 2>&1 |
            Tee-Object -FilePath $logB
        if ($LASTEXITCODE -ne 0 -or -not (Select-String -LiteralPath $logB -SimpleMatch 'PASS: Stage A crash after flush' -Quiet)) {
            throw "$config Test B failed or did not reach its checkpoint."
        }
        ctest @test -E '^snapshot_store_unc_tests$' --output-junit (Join-Path $logs "$config-local.xml")
        if ($LASTEXITCODE -ne 0) { throw "$config lokale CTest-Suite: $LASTEXITCODE" }
    }
} finally {
    $env:TEMP, $env:TMP, $env:SYNCTOY_TEST_UNC_STORE_ROOT = $oldTemp, $oldTmp, $oldUnc
    Stop-Transcript
    Write-Output "Logs: $logs"
}
```

A muss die Ausgabe `PASS: Stage A foreign same-content target` erreichen. B muss anschließend `PASS: Stage A crash after flush` ausgeben. Der Kindprozess-Exitcode 73 ist nur im vorgesehenen Test B und mit erfolgreichen nachfolgenden Recovery-Prüfungen zulässig. Der Lauf stoppt beim ersten Fehler und lässt das Laufverzeichnis bestehen.
