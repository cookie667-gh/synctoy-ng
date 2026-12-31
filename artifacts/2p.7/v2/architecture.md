# Architektur und NTFS-Prüfschritte

## Garantien und Alternativen

| Verfahren | Eignung |
| --- | --- |
| Geprüftes Zielhandle ohne `FILE_SHARE_DELETE` und Rename mit Replace | Der Schutz blockiert auch den eigenen Austausch. |
| Zielhandle mit `FILE_SHARE_DELETE` und Rename mit Replace | Ein fremder Prozess kann den Namen ändern. Der Rename prüft keine erwartete Ziel-ID. |
| TxF oder Oplock | Die bisherigen Versuche liefern keinen Nachweis für Identitätsbindung und erfolgreichen eigenen Austausch unter denselben Bedingungen. |
| Original am geprüften Handle umbenennen, Stage ohne Replace installieren | Kandidat für Datenerhalt. Der Zielname kann fehlen. Eine konkurrierende Neuanlage muss die Installation blockieren. |
| Exklusive Kontrolle des Namensraums oder bedingter Austausch durch das Dateisystem | Würde eine Grundlage für einen durchgängig sichtbaren Wechsel liefern. Für das bestehende Windows-Prozessmodell ist kein solcher Weg nachgewiesen. |

Als Referenz dienen die [NTFS-Ersetzungstests](../../2n.2/v1/), die [Bewertung des atomaren Austauschs](../../2n.4/v1/) und der [NTFS-Prüfstand](../../2n.6/v1/). SMB ist für diese Untersuchung und für mutierende Konfliktauflösung ausgeschlossen.

## Transaktionsmodell für eine spätere Implementierung

- **Quelle übernehmen** installiert die gewählte Quellversion am Ziel. **Ziel übernehmen** erhält die Zielversion und überträgt sie bei genehmigter Gegenrichtung zur Quelle. In beiden Richtungen muss die jeweils verdrängte Version vorher separat gesichert werden. **Überspringen** hält den Konflikt offen.
- Das bestehende Journal bindet die Entscheidung an Paar, Lauf, Konflikt, Pfad, Richtung und Basisgeneration. Vor einer Mutation werden geprüfte Objektidentitäten, Größe und SHA-256 sowie Identität und Inhalt der gesicherten Gegenkopie festgehalten. Ein gleicher Hash bei abweichender Datei-ID genügt nicht. Fehlende Belege oder unklare Zustände blockieren die Mutation.
- Die Absicht für jeden kritischen Schritt muss vor der Dateisystemoperation persistiert werden. Recovery prüft die tatsächlichen Artefakte und ihre Identitäten. Eine fremde Datei am Ziel blockiert jede Installation und jedes automatische Zurückschieben. Ein bereits anhand der Stage-ID und des Inhalts bestätigtes Ziel wird bei wiederholter Recovery nur erneut geprüft.
- Erst nach vollständiger Nachprüfung darf eine neue gemeinsame Basis veröffentlicht werden. Der Abschlussnachweis bindet die Entscheidung, die beteiligten Pfade und Objektbelege, die gesicherte Gegenkopie und die bestätigte Generation an den abgeschlossenen Journalzustand. Ein unklarer Veröffentlichungsstatus bleibt gesperrt, bis der erwartete Snapshot über `CURRENT` eindeutig bestätigt ist. `secured` allein genügt weder als Abschlussnachweis noch zur Aufhebung einer Orphan-Sperre.
- Die Variante mit zwei Umbenennungen wäre eine eigene Entscheidung über die erlaubte Sichtbarkeit des Zwischenzustands. Prozessabbruchtests belegen außerdem keine Stromausfallsicherheit für NTFS-Verzeichniseinträge.

## Nativer Prototyp

In einem separaten, sauberen Windows-Testcheckout mit Visual Studio 2026 und MSVC x64 ausführen. Der Patch verändert ausschließlich den separaten Prüfstand. Das Laufverzeichnis muss auf lokalem NTFS liegen.

```powershell
git apply --check artifacts/2p.7/v2/restart-probe.patch
if ($LASTEXITCODE) { throw 'Patchprüfung fehlgeschlagen' }
git apply artifacts/2p.7/v2/restart-probe.patch
if ($LASTEXITCODE) { throw 'Patch konnte nicht angewendet werden' }
$run = Join-Path $env:LOCALAPPDATA ("synctoy-ng-2p7-v2-" + [guid]::NewGuid().ToString('N'))
$build = Join-Path $run 'build'
New-Item -ItemType Directory -Path $run | Out-Null
cmake -S artifacts/2n.6/v1 -B $build -G 'Visual Studio 18 2026' -A x64
if ($LASTEXITCODE) { throw 'Konfiguration fehlgeschlagen' }
foreach ($cfg in 'Debug', 'Release') {
    cmake --build $build --config $cfg
    if ($LASTEXITCODE) { throw "Build fehlgeschlagen ($cfg)" }
    & (Join-Path $build "$cfg\ntfs_lock_probe.exe") --run $run exchange-restart-
    if ($LASTEXITCODE) { throw "Prüfstand fehlgeschlagen ($cfg)" }
}
```

| Fall | Erwarteter Befund |
| --- | --- |
| `exchange-restart-install` | Nach dem Worker-Abbruch bleibt das geprüfte Original unter dem temporären Namen erhalten. Die Stage wird bei freiem Zielnamen installiert. Erneute Prüfung bestätigt dieselbe Stage-ID. |
| `exchange-restart-collision` | Der Prüfstand belegt den Namen zwischen Prüfung und Installation mit einer Datei, deren Inhalt dem Original entspricht. Der Rename ohne Replace meldet eine Kollision. Fremde Datei, Original, Backup und Stage bleiben erhalten. |
| `exchange-restart-already-installed` | Nach dem Worker-Abbruch nach Installation wird das Ziel an der Stage-ID erkannt. Es erfolgt kein zweiter Austausch. |

Die Befunde in den pro Lauf erzeugten `results.txt` und `results.json` prüfen. Der überlebende Testcontroller hält die Referenz-IDs im Speicher. Die neuen Fälle prüfen einen Worker-Abbruch und den anschließenden Wiederanlauf im Testcontroller. Ein persistenter Auflösungsnachweis, der Neustart der gesamten Anwendung und Stromausfallverhalten bleiben separat zu prüfen.
