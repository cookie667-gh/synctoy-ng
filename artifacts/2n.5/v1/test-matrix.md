# 2n.5 v1 | Nativer Prüfplan

**Status aller neuen Versuche**: ausstehend. Die Matrix definiert
Abnahmekriterien für die Diagnose, keine erwarteten Ist-Ergebnisse.
Verwendet werden zwei MSVC-x64-Prozesse auf demselben lokalen
NTFS-Volume, mit gleichem nicht erhöhtem Benutzer-Token. Jede Zeile
erhält ein exklusiv angelegtes Testverzeichnis mit eigenen Dateien.
Kein echter Synchronisationspfad wird verwendet.

## Versuchsaufbau

1. A legt `target.bin`, `stage.bin`, `backup.bin` und die
   Fremddatei im geprüften Eltern an. Per `FileIdInfo` jeweils
   Volumeseriennummer und vollständige 128-Bit-ID erfassen. Beim
   Gleichinhaltstest Originalbytes separat in die Fremddatei
   schreiben und unterschiedliche IDs verifizieren. Für Stage und
   Backup auch Inhalt, Größe und Flushing protokollieren. Den
   Eltern-Handle wie im Produkt gegen DELETE öffnen und Eltern-ID
   in jeder Phase prüfen. Reparse Points und andere Volumes abweisen.
2. A und B synchronisieren über Ereignisse. B bestätigt
   `bereit`, `Aufruf beginnt` und `Aufruf beendet`.
   A signalisiert nach Erwerb des Guards und Prüfung der Ziel-ID.
   Ein Timeout ist ein Hängeverdacht. Für einen Oplock-Wartenachweis
   zusätzlich den korrelierten Break mit `ACK_REQUIRED`, fehlende
   API-Rückkehr vor ACK und Fortsetzung nach ACK protokollieren.
   Das Startsignal allein belegt keinen Kernel-Eintritt. Einen
   nie abgeschlossenen Aufruf nach dem Watchdog als unklar markieren.
3. B startet zunächst jede einzelne Konkurrenzoperation bei
   gehaltenem Schutz ohne A-Rename. Dann neue Fixture für A-Rename
   allein, danach für A-Rename bei einer nachgewiesenen wartenden
   Fremdoperation. A führt seinen Rename auf einem eigenen Thread aus,
   damit die Steuerung Break und API-Rückkehr getrennt beobachten kann.
   Eigenen und fremden Replace jeweils mit identischen Flags, Rechten
   und dem gleichen Zielnamen versuchen. Keine Sonderbehandlung
   anhand des erwarteten Gegenprozesses.
4. Namen und offene Handles nach Guard-Erwerb, vor Aufruf, nach
   Fremdoperation, nach Austausch und nach Freigabe prüfen, soweit die
   zusätzliche Öffnung probeweise keinen Break auslöst.
   Identitätsöffnungen separat protokollieren. Beobachter, die
   eigenständig den Guard stören, in einem Kontrolllauf isolieren.
   NtSetInformationFile-Rückgabe und finalen I/O-Status ausgeben,
   Win32-Übersetzung separat ausweisen. Bei Win32-APIs den
   unmittelbaren `GetLastError()` im Fehlerfall protokollieren.
   PID, Sequenznummer, API, Access, Share, Flags, Break-Stufe und
   ACK-Status gehören zur jeweiligen Messzeile.
5. Positives Kriterium: Die eigene Operation kann mit gehaltenem
   Schutz wirksam werden. B kann den geprüften Namen bis zu diesem
   Zeitpunkt weder umhängen noch löschen noch ersetzen und den alten
   Inhalt nicht verändern. Eine erfolgreiche B-Operation nach dem
   eigenen Commit wird zeitlich getrennt ausgewiesen. Wenn B vorher
   erfolgreich ist, gilt der Kandidat als widerlegt. Wenn A nur nach
   Freigabe des Namenschutzes fortfahren kann, ist er ungeeignet.

| Fremdoperation | Messung und Kontrolle |
| --- | --- |
| Rename des Ziels weg, Rename des Elternverzeichnisses | B öffnet mit DELETE, meldet Ergebnis des Opens und des Rename getrennt. Elternvergleich separat mit und ohne Produkt-Pin, um die Quelle der Schutzwirkung zu unterscheiden. |
| Löschen des Ziels | `DeleteFileW` sowie handlebasierte `FileDispositionInfo` und `FileDispositionInfoEx` mit POSIX-Semantik getrennt ausführen. |
| Replace aus eigenem Stage-Handle | B verwendet auch `NtSetInformationFile(FileRenameInformationEx)` mit `0x03`, passendem Eltern-Handle und synchronem Stage-Handle. |
| Ersetzen durch gleiche Bytes | Wie zuvor, aber Fremdobjekt mit Bytes des Originals. Erfolgs- und Recovery-Auswertung ausschließlich mit Objektidentität plus Inhaltsprüfung. |
| Präexistierende Handles | B öffnet vor A und hält Varianten mit Read, Write und DELETE, separat mit passenden Shares und mit fehlender DELETE-Freigabe. Bereits offenen Handle erneut für Mutation einsetzen. Guard-Erwerb darf fail-closed enden. |
| Schreiben im Austauschfenster | B versucht `WriteFile` bzw. Truncate an identifiziertem Ziel. Den Konkurrenzversuch in geschützter Phase mit Barrier starten und zusätzlich beim Austausch wiederholen. Optional vorher angelegte schreibbare Mapping-View als eigener Fall. |
| Prozessabbruch | A vor Veröffentlichung, mit wartendem I/O, nach eigenem Namespace-Wechsel und vor Journalquittung beenden. Kind beenden und separat Recovery unter neuer Prozess-ID prüfen. Kein automatischer Neuversuch. |

## Guard-Varianten und Reihenfolge

1. **Kontrollen**: Historische A/B/C mit derselben Rename- und
   Share-Konfiguration als Baseline verwenden. In neuen
   Vergleichsläufen native Fehlercodes und Datei-IDs erneut erfassen.
2. **Oplock modern**: Ziel asynchron mit
   `FILE_FLAG_OVERLAPPED` öffnen und `FSCTL_REQUEST_OPLOCK` per
   `DeviceIoControl` mit R, RH, RW und RWH getrennt anfordern.
   Original/NewOplockLevel und Flags protokollieren.
   `ERROR_IO_PENDING` für die ausstehende Oplock-Anforderung
   von einem abgelehnten Grant unterscheiden. Basislauf mit Shares
   READ|DELETE und ohne WRITE-Freigabe, Kontrolllauf mit allen Shares,
   damit ein Share-Fehler nicht als Oplock-Schutz erscheint.
   Kein ACK vor A-Rename. Anschließend ACK in der geforderten
   Stufe, falls erforderlich, als eigener Messpunkt. Mit
   zusätzlich angefordertem Verzeichnis-R/RH und nur
   Verzeichnis-R/RH wiederholen. Bei inkompatiblem Grant das
   Capability-Ergebnis festhalten. Bestehende Prüf- und Backup-Handles
   zunächst wie im Produkt halten, ihre Rolle bei Grant-Fehlern
   anschließend in einem isolierten Kontrolllauf klären.
3. **Oplock klassisch**: Level 1, Level 2, Batch und Filter mit den
   jeweiligen Legacy-FSCTLs als Kontrollen der dokumentierten
   Kategorien behandeln. Den ACK-Pfad nach Typ wählen und auch
   implizites ACK bei Handle-Close oder Prozessabbruch prüfen.
4. **TxF**: `CreateTransaction`, dann Ziel mit
   `CreateFileTransactedW(OPEN_EXISTING)` als Schreiber öffnen,
   mit breitem Share-Mode als Kontrolle gegen rein klassische
   Share-Ablehnung. Reparse Points ablehnen. Die verifizierte Ziel-ID
   aus diesem Handle erfassen. Den Handle bis zum
   `CommitTransaction` oder `RollbackTransaction` halten.
   Je frische Fixture für `MoveFileTransactedW` mit
   `MOVEFILE_REPLACE_EXISTING` sowie für `SetFileInformationByHandle`
   (`FileRenameInfo`, Replace aktiv) auf dem über dieselbe Transaktion
   geöffneten Stage-Handle. Beide Namen liegen auf demselben
   NTFS-Volume. Zur Kontrolle dieselbe Sequenz mit rein lesend
   eröffnetem Ziel-Handle und eine komplett nicht-transaktionale
   Vergleichsvariante ausführen. Zustand aus beiden Prozess-Sichten
   vor und nach Commit protokollieren. Wenn der bloße Schreib-Open
   den Zielnamenschutz nicht durchsetzt, einen gesonderten
   Capability-Versuch mit einem dokumentierten, transaktionalen
   Schreib-Eingriff am ausschließlich synthetischen Testobjekt
   durchführen. Eine zusätzliche sichtbare Mutation der
   genehmigten Originaldatei ist keine freigegebene Produktlösung.
   `ERROR_TRANSACTIONAL_CONFLICT`, Sharing Violation und
   Nichtverfügbarkeit separat erfassen. Vor Commit abbrechen, im
   Commit-Fenster abbrechen und expliziten Rollback separat prüfen.
   Keine Wiederholung über einen nicht-transaktionalen API-Pfad.

Erst nach positiver nativer Evidenz folgt ein Entwurf für den
Produktionspfad. Seine Abnahme erfordert zusätzlich die vorhandenen
Tests für Original-Backup, Journal, aktuelle Generation, fehlende
oder ersetzte Sicherung und Recovery mit gleichinhaltigem Fremdobjekt
sowie die vollständigen nativen Projektläufe in beiden Konfigurationen.

## Variante E | Konkurrenz zwischen zwei Renames

A öffnet das Original als `GENERIC_READ | DELETE` mit
`FILE_SHARE_READ` vor der letzten Identitätsprüfung und behält
diesen Handle für den ersten handle-relativen No-Replace-Rename.
Ergebnisse der Share-Prüfung bei vorhandenen Lese-, Schreib- oder
DELETE-Handles dokumentieren. B kann an separaten Barrieren vor
Rename 1, zwischen den Renames und nach Rename 2 starten. Für den
Hold-Vergleich bleiben Original- und Eltern-Handle in A offen.
A liest vor Rename 2 ID und Inhalt unter Old. Für Rename 2 den
Stage-Handle und ebenfalls No-Replace verwenden.

| B-Aktion oder Abbruchpunkt | Nachweis aus der Fixture |
| --- | --- |
| B ersetzt unmittelbar vor Rename 1, fremde ID auch bei gleichen Bytes | Bei gehaltenem kompatiblem Guard muss der Fremdversuch abgewiesen werden. Ist die Namensänderung bereits vor Erwerb erfolgt, muss die ID-Prüfung stoppen. In keinem Fall darf A das fremde Objekt nach Old verschieben. |
| Old-Name ist bereits belegt | Rename 1 scheitert. Ziel, Old, Backup und Stage behalten ihre IDs und Inhalte. |
| B öffnet den ursprünglichen Zielnamen nach Rename 1 | Eine fehlende Namensauflösung belegt, dass die beiden Renames keine atomare Ersetzung bilden. |
| B erstellt nach Rename 1 am alten Zielnamen eine Datei oder benennt eine dorthin um | Rename 2 meldet Kollision. Ziel-ID und fremde Bytes bleiben gleich. Original unter Old und Backup bleiben erhalten. Mit gleichen Bytes und anderer ID wiederholen. |
| B versucht Old oder das Elternverzeichnis auszutauschen | Ablehnung bei gehaltenem Schutz prüfen. Unerwartete Identität blockiert Installation und Recovery, auch wenn der Inhalt übereinstimmt. |
| Abbruch vor Rename 1, nach Rename 1, nach Dauerhaftigkeit des Old-Eintrags, nach Rename 2 | Neuer Prozess erfasst Ziel-, Old-, Stage- und Backup-ID und vergleicht die persistierten Absichten. Zwischenzustand und fremdes Ziel bleiben unterscheidbar. Keine implizite Wiederholung oder Rückbenennung. |
| B belegt das Ziel vor einem ausdrücklich geprüften Rückbenennungsversuch der Fixture | Auch Rückbenennung mit No-Replace muss abbrechen. Tabellieren, welches Objekt unter jedem Namen verbleibt. |

## Native Projektläufe mit MSVC x64

Aus einer **Developer PowerShell for VS 2026** im vollständigen
Windows-Worktree mit dem 2m–2n.2-Arbeitsstand ausführen. Die
Konfiguration benötigt CMake mit Generator `Visual Studio 18 2026`.
Das Skript prüft ein lokales NTFS-Volume und legt einen neuen
Build- und Log-Ordner an. Für CTest werden pro Konfiguration eigene
Test-Temp-Verzeichnisse auf diesem Volume verwendet. Ein Buildfehler
überspringt nur die entsprechenden Testläufe. Der optionale SMB-Test
wird für diesen Prüflauf bewusst separat gehalten.

```powershell
$ErrorActionPreference = 'Stop'
if ([Environment]::OSVersion.Platform -ne 'Win32NT') { throw 'Windows erforderlich.' }
$root = Join-Path $env:LOCALAPPDATA ('synctoy-ng-builds\2n5-' + [guid]::NewGuid().ToString('N'))
$drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($root))
if ($drive.DriveType -ne 'Fixed' -or $drive.DriveFormat -ne 'NTFS') {
    throw 'Build- und Fixture-Pfad müssen auf lokalem NTFS liegen.'
}
$project = (Get-Location).Path
if (-not (Test-Path -LiteralPath (Join-Path $project 'src\snapshot_store.cpp'))) {
    throw 'Zuerst in den vollständigen Windows-Worktree wechseln.'
}
$build = Join-Path $root 'build'
$logs = Join-Path $root 'logs'
New-Item -ItemType Directory -Path $logs | Out-Null

function Invoke-Logged {
    param([string]$Log, [string]$Exe, [string[]]$Arguments)
    # Start-Process redirects the raw streams without reformatting native stderr.
    # All arguments here are fixed switches or Windows file paths.
    $commandLine = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $proc = Start-Process -FilePath (Get-Command $Exe -CommandType Application).Source `
        -ArgumentList $commandLine -NoNewWindow -Wait -PassThru `
        -RedirectStandardOutput (Join-Path $logs "$Log.stdout.log") `
        -RedirectStandardError (Join-Path $logs "$Log.stderr.log")
    Add-Content -LiteralPath (Join-Path $logs 'exit-codes.txt') -Value "$Log $($proc.ExitCode)"
    return $proc.ExitCode
}

Get-CimInstance Win32_OperatingSystem | Select-Object Caption, Version, OSArchitecture |
    Out-File (Join-Path $logs 'environment.txt')
$drive | Select-Object Name, DriveType, DriveFormat | Out-File (Join-Path $logs 'environment.txt') -Append
git status --short --branch | Out-File (Join-Path $logs 'source.txt')
git rev-parse HEAD | Out-File (Join-Path $logs 'source.txt') -Append
Get-FileHash src\snapshot_store.cpp, tests\execution_journal_tests.cpp |
    Out-File (Join-Path $logs 'source.txt') -Append
[void](Invoke-Logged 'cmake-version' 'cmake.exe' @('--version'))
[void](Invoke-Logged 'ctest-version' 'ctest.exe' @('--version'))
$status = Invoke-Logged 'configure' 'cmake.exe' @(
    '-S', $project, '-B', $build, '-G', 'Visual Studio 18 2026', '-A', 'x64',
    '-DBUILD_TESTING=ON')
if ($status -ne 0) { throw "CMake configure failed ($status). Logs: $logs" }
Copy-Item -LiteralPath (Join-Path $build 'CMakeFiles\CMakeConfigureLog.yaml') -Destination $logs
$caches = Get-ChildItem (Join-Path $build 'CMakeFiles') -Recurse -Filter CMakeSystem.cmake
$caches | Get-Content | Out-File (Join-Path $logs 'cmake-system.txt')
if (-not (($caches | Get-Content) -match '^set\(CMAKE_CROSSCOMPILING "FALSE"\)')) {
    throw 'Native CMake-Konfiguration konnte nicht bestätigt werden.'
}

$oldTemp = $env:TEMP
$oldTmp = $env:TMP
$oldUnc = $env:SYNCTOY_TEST_UNC_STORE_ROOT
try {
    Remove-Item Env:SYNCTOY_TEST_UNC_STORE_ROOT -ErrorAction SilentlyContinue
    foreach ($config in 'Debug', 'Release') {
        $env:TEMP = (New-Item -ItemType Directory -Path (Join-Path $root "fixture-$config")).FullName
        $env:TMP = $env:TEMP
        $built = Invoke-Logged "build-$config" 'cmake.exe' @('--build', $build, '--config', $config)
        if ($built -ne 0) { continue }
        $test = @('--test-dir', $build, '-C', $config, '--output-on-failure', '--verbose')
        [void](Invoke-Logged "ctest-$config" 'ctest.exe' ($test + @(
            '--output-junit', (Join-Path $logs "$config.junit.xml"))))
        [void](Invoke-Logged "targeted-$config" 'ctest.exe' ($test + @(
            '--no-tests=error', '-R', '^(execution_journal_tests|sync_cli_tests|ntfs_replacement_regression_tests)$')))
    }
} finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
    $env:SYNCTOY_TEST_UNC_STORE_ROOT = $oldUnc
}
Write-Output $logs
```

Prüfen, dass der gezielte Lauf alle drei Suites auflistet. Die
JUnit-Dateien sowie die vollständigen Streams bleiben getrennt.
Bei einem noch unveränderten Produktionsstand sind die historisch
gemeldeten Win32-32-Fehler in den beiden Produktionssuites weiterhin
möglich. Das Bestehen der Regression für den erwarteten Fehler ist
kein Nachweis einer erfolgreichen Produktionsersetzung.
