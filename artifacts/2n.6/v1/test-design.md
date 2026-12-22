# 2n.6 v1 | Aufbau und native Ausführung

Der Sperrtest hat ein eigenes CMake-Projekt. Er bindet keine
SyncToy-NG-Bibliothek ein. Die Quelldateien liegen im Arbeitsstand
unter `artifacts/2n.6/v1/`. Voraussetzung für die folgenden Befehle
ist der lokale Stand mit diesen Quelldateien. Der veröffentlichte
Dokumentationsstand enthält sie erst nach gesonderter Freigabe.

## Build und Wiederholung

In einer **nicht erhöhten Developer PowerShell für Visual Studio**
aus dem Repository-Wurzelverzeichnis ausführen. Für den angegebenen
Generator ist CMake mit Unterstützung für Visual Studio 18
erforderlich. Falls ein anderer bereits installierter nativer
VS-Generator verwendet wird, nur den Generatornamen anpassen.
Keine Build-Artefakte im Repository.

```powershell
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path .\artifacts\2n.6\v1).Path
if (-not (Test-Path -LiteralPath (Join-Path $source 'ntfs_lock_probe.cpp'))) {
    throw 'Die eigenständige Quelldatei von 2n.6 fehlt im Worktree.'
}
$root = Join-Path $env:LOCALAPPDATA ('synctoy-ng-builds\2n6-' + [guid]::NewGuid().ToString('N'))
$drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($root))
if ($drive.DriveType -ne 'Fixed' -or $drive.DriveFormat -ne 'NTFS') {
    throw 'Ein lokales NTFS-Volume ist erforderlich.'
}
$build = Join-Path $root 'build'
$logs = (New-Item -ItemType Directory -Path (Join-Path $root 'logs')).FullName

function Invoke-ProbeLogged {
    param([string]$Label, [string]$Program, [string[]]$Arguments)
    $argumentsQuoted = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $proc = Start-Process -FilePath $Program -ArgumentList $argumentsQuoted `
        -NoNewWindow -Wait -PassThru `
        -RedirectStandardOutput (Join-Path $logs "$Label.stdout.log") `
        -RedirectStandardError (Join-Path $logs "$Label.stderr.log")
    Add-Content -LiteralPath (Join-Path $logs 'exit-codes.txt') -Value "$Label $($proc.ExitCode)"
    return $proc.ExitCode
}

$cmake = (Get-Command cmake.exe -CommandType Application).Source
[void](Invoke-ProbeLogged 'cmake-version' $cmake @('--version'))
Get-FileHash (Join-Path $source 'ntfs_lock_probe.cpp'), (Join-Path $source 'CMakeLists.txt') |
    Out-File (Join-Path $logs 'source-hashes.txt')
$code = Invoke-ProbeLogged 'configure' $cmake @(
    '-S', $source, '-B', $build, '-G', 'Visual Studio 18 2026', '-A', 'x64')
if ($code -ne 0) { throw "CMake fehlgeschlagen ($code). Logs unter $logs" }
Copy-Item -LiteralPath (Join-Path $build 'CMakeFiles\CMakeConfigureLog.yaml') -Destination $logs

foreach ($config in 'Debug', 'Release') {
    $code = Invoke-ProbeLogged "build-$config" $cmake @('--build', $build, '--config', $config)
    if ($code -ne 0) { continue }
    $probe = Join-Path $build "$config\ntfs_lock_probe.exe"
    [void](Invoke-ProbeLogged "list-$config" $probe @('--list'))
    [void](Invoke-ProbeLogged "full-$config" $probe @('--run', $root))
    foreach ($case in 'txf-writer-same-commit', 'oplock-rh-replace', 'oplock-rwh-replace',
        'oplock-file-and-dir-rh-replace', 'exchange-race', 'exchange-crash-') {
        [void](Invoke-ProbeLogged "repeat-$config-$case" $probe @('--run', $root, $case))
    }
}
Write-Output $root
```

Der optionale Präfixfilter akzeptiert eine Test-ID oder eine Gruppe.
Jeder Start legt unter dem angegebenen bestehenden Pfad einen neuen
`ntfs-probe-{GUID}`-Ordner an. Der Controller prüft ein natives
Windows 10 oder 11 auf AMD64, ein nicht erhöhtes Token, NTFS auf
einem festen Volume und Pfadkomponenten ohne Reparse Points. B wird
mit demselben Prozess-Token wie A gestartet. Alle Dateinamen sind fest
vorgegeben, und alle Ausgangsdateien werden mit `CREATE_NEW` erzeugt.
Normale erfolgreiche Diagnosen bereinigen nur die geprüften IDs
der eigenen Dateien über Handles. Die Prozessprotokolle verbleiben.
Abbruch-, Fehler-, Capability- und unklare Fälle behalten ihre
Dateien. Für die spätere Veröffentlichung nur Text- und JSON-Logs
ohne persönliche Angaben übernehmen.

## Versuchsablauf

Der Controller startet jeden Fall in einem eigenen Windows-Job. Die feste Fallgrenze beträgt 24 Sekunden
ab Start des Fallprozesses. Nach der Grenze beendet der Controller
den Prozessbaum und wartet auf die Bestätigung, bevor er den
Dateisystemzustand liest. Ereignisse trennen die Startfreigabe,
Bereitschaft unmittelbar vor dem Konkurrenzaufruf, Freigabe des
Aufrufs, API-Rückkehr und Nachbeobachtung. Ein Startsignal allein
belegt keinen Kernel-Eintritt. Bei `exchange-race` gibt A Bs
Konkurrenzaufruf direkt vor dem eigenen zweiten Rename frei.
Wiederholungen bleiben erforderlich, um verschiedene Reihenfolgen
zu erfassen.

| Gruppe | Matrix | Messkriterium |
| --- | --- | --- |
| `txf-` | TxF-Schreibhandle, TxF-Lesehandle, nicht transaktionale Kontrolle. Jeweils Rename, Delete, Replace, Gleichinhalt-Replace und Write. Commit und Rollback getrennt, soweit eine Transaktion existiert. | A erfasst die ID erst nach Erwerb des Zielhandles und hält diesen bis nach Finalisierung. A verwendet `MoveFileTransactedW` für Stage→Ziel und erfasst die innere und äußere Sicht. B misst vor und nach seiner Operation und nach A. Bei abgewiesenem TxF-Open gibt es keinen Fallback. |
| `oplock-` | R, RH, RW, RWH, Level 1, Level 2, Batch, Filter, Verzeichnis-R/RH und kombinierter Datei-/Verzeichnis-RH. Rename, Delete, Replace, Gleichinhalt-Replace und Write. | A protokolliert den anstehenden FSCTL, den Break-Status und den ACK getrennt. Beim Replace verwenden A und B denselben handle-relativen `FileRenameInformationEx`-Aufruf mit Flags `0x03` und denselben Stage-Zugriff und Share-Modus. A startet den eigenen Rename vor ACK. Eine späte Rückkehr nach ACK oder nach Schließen des Handles zählt nicht als Erfolg mit Schutz. |
| `exchange-` | Fremdes Replace vor Rename 1, Belegung der Lücke mit abweichenden und gleichen Bytes, zwei konkurrierende No-Replace-Renames, Write/Delete des herausgenommenen Originals und Prozessabbruch vor, zwischen und nach den Renames. | Der erste Rename verwendet den geprüften Originalhandle mit READ und DELETE, der zweite den Stage-Handle. Beide arbeiten relativ und ohne Replace-Flag. B beobachtet die Namenslücke separat. Controller prüft die Prozessabbruchzustände anhand der Baseline-IDs und Inhalte, ohne Recovery-Mutation. |

**Ergebnisgrenzen:** Der TxF-Teil misst genau die
`MoveFileTransactedW`-Variante aus 2n.5. Die gesonderte TxF-Option
`SetFileInformationByHandle(FileRenameInfo)` ist nicht Teil dieses
Programms. Beim Oplock-Test kann eine Zeitgrenze einen hängenden oder
noch nicht eingeplanten Aufruf bedeuten. Auch eine beobachtete
Benachrichtigung ohne ACK ist kein allgemeiner Nachweis einer
Blockierung. Die A- und B-Ereignisse sind daher gemeinsam mit den
Rückgabewerten und IDs auszuwerten. Das Crash-Experiment simuliert
einen Prozessabbruch, keinen Stromausfall. Es identifiziert
Wiederherstellungszustände anhand der unveränderten Fixture.
Es führt keine SyncToy-Recovery und keine Rückbenennung aus.

## Protokolle und Auswertung

- `results.json` enthält alle vollständigen Ereignisse. Pro Prozess
  bleiben die Rohdaten als JSONL und Text erhalten. Für die
  prozessübergreifende Reihenfolge nach `qpc` sortieren. UTC-Zeiten
  sind Windows-FILETIME-Werte. Die QPC-Frequenz steht im
  Umgebungsereignis.
- Die Datei-ID ist die Seriennummer aus `FILE_ID_INFO` plus alle
  128 ID-Bits. Die zusätzliche Volume-Seriennummer im
  Umgebungsereignis stammt aus `GetVolumeInformationW`. Ein
  verweigerter Identitätszugriff erscheint als Fehler mit leerer ID.
  Die Gleichinhalt-Datei enthält dieselben Bytes in einem separat
  angelegten Objekt. Dessen ID wird mit der Original-ID verglichen.
- `NtSetInformationFile` protokolliert NTSTATUS, I/O-Statusblock und
  Win32-Übersetzung. Win32-Aufrufe protokollieren den unmittelbar
  gelesenen `GetLastError()`. Für APIs ohne nativen Rückgabestatus
  ist `ntstatus` leer. Bei asynchronen Oplock-Abschlüssen steht der
  beobachtbare Status in `iosb_status`.
- Exitcode `0` bedeutet, dass die Diagnose die erwartete Sequenz
  abschließen konnte. Eine gezeigte sichtbare Lücke bei E ist ein
  gültiges Diagnoseergebnis. Exitcode `2` signalisiert etwa einen
  abgewiesenen Schutz, eine Capability-Grenze, einen Fehler,
  einen Timeout oder unvollständige Evidenz. Der Ereignisstrom
  nennt die jeweilige API und trennt unter anderem
  `sharing_violation`, `transactional_conflict` und `unavailable`.
- `assessment` beschreibt die Beobachtung des einzelnen Falls.
  Ein erfolgreicher Rename, eine abgewehrte Fremdoperation oder
  eine eindeutig erkennbare Crash-Fixture allein rechtfertigen
  keine Freigabe. `safety_requirement_demonstrated` bleibt in
  diesem Diagnoseprogramm bewusst `false`. Eine Freigabe setzt
  konsistente native Evidenz über die ganze Matrix und eine
  belastbare Zusage für die Plattform voraus.
