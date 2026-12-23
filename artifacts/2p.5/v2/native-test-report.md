# Nativer Testbericht | conflict-copy-crash

## Prüfstand und Schutz des Arbeitsbaums

Vor Beginn stand `codex/2c1-unc-smb-tests` lokal und auf GitHub bei `7c160f97cc6207bf440e455da64c3c1c9d4a01b5`. Der Index war leer. Lokal geändert waren `src/snapshot_store.cpp`, `src/snapshot_store_test_access.h` und `tests/execution_journal_tests.cpp`. Unversioniert waren `artifacts/2p.4/v3/summary.md` und `artifacts/2p.4/v4/summary.md`. Diese Dateien blieben unangetastet.

Host war Linux x86-64 auf OverlayFS. Windows-Version, MSVC-Version, native Build-Konfiguration, Testlaufwerk, tatsächliche Exitcodes und Laufzeitprotokolle sind für diesen Auftrag nicht verfügbar. Es gab keinen Ersatzlauf.

## Geplanter nativer Aufruf

Den vorhandenen Windows-Checkout mit dem bereits geprüften Stage-A-Quellstand in einer nicht erhöhten PowerShell verwenden. Branch, HEAD und anwendbare lokale Patches festhalten. Quellcheckout, Build und Testdaten auf einem festen lokalen NTFS-Volume halten. Für die isolierte native Konfiguration Build Testing aktivieren und einen installierten MSVC-x64-Generator verwenden. Die 2p.4-v2-Anleitung zeigt die Umgebungskontrolle und den Aufbau isolierter Verzeichnisse. [Windows-Anleitung](../../2p.4/v2/windows-run.md)

Für einen bereits konfigurierten nativen x64-Build ist `$build` das lokale Buildverzeichnis und `$log` der Pfad für das vollständige Protokoll.

```powershell
cmake --build $build --config Debug
if ($LASTEXITCODE -ne 0) { throw "Debug-Build fehlgeschlagen ($LASTEXITCODE)" }
ctest --test-dir $build -C Debug -R '^sync_cli_tests$' --no-tests=error --output-on-failure --verbose 2>&1 |
    Tee-Object -FilePath $log
$ctestExit = $LASTEXITCODE
"CTest exit code: $ctestExit" | Tee-Object -FilePath $log -Append
```

Der Kindprozessmodus `--conflict-copy-crash` ist Teil des Szenarios und wird nicht isoliert als vollständiger Test aufgerufen. Erfolgsnachweis sind sowohl CTest-Exitcode 0 als auch `PASS: Stage A crash after flush, artifact ID verification, and unchanged baseline`. [Vorhandener Testcode](https://github.com/cookie667-gh/synctoy-ng/blob/7c160f97cc6207bf440e455da64c3c1c9d4a01b5/tests/sync_cli_tests.cmake#L445)

## Prüfschritte

| Prüfschritt | Ergebnis 2p.5 v2 | Erwartung im bestehenden Test |
| --- | --- | --- |
| Nativer Debug-Build und CTest | NICHT AUSGEFÜHRT | Build erfolgreich, CTest 0 und Stage-A-Erfolgsmarker |
| Abbruch nach Flush | NICHT AUSGEFÜHRT | Kindprozess liefert exakt 73, danach genau eine Konfliktkopie |
| Fremde byte-identische Konfliktkopie | NICHT AUSGEFÜHRT | Recovery-Aufruf liefert 5 und meldet unerwartete Identität oder Inhalt |
| Wiederaufnahme der ursprünglichen Kopie | NICHT AUSGEFÜHRT | Recovery-Aufruf liefert ebenfalls 5, meldet aber verifizierte und gesicherte Kopie. Exitcode 5 signalisiert hier den verbleibenden Konflikt. |
| CURRENT und Generation nach Recovery | NICHT AUSGEFÜHRT | Gleiche SHA-256-Werte von CURRENT vor und nach dem Abbruchpfad, keine Generation 2 |
| Ursprüngliches Ziel und Konfliktinhalt | NICHT AUSGEFÜHRT | Ziel enthält weiterhin `old contents`, Konfliktkopie enthält `new conflict bytes` |
| Kein unberechtigter zweiter Schreibversuch | NICHT AUSGEFÜHRT | Der Test prüft Ablehnung und Endzustand. Er misst die Schreibaufrufe und Artefaktzahl nach erneuter Recovery nicht direkt. |
| Konkrete Dateiidentitäten und SHA-256 der Konfliktkopie | NICHT AUSGEFÜHRT | Die Identität wird über Ablehnung und Bestätigung geprüft. Der bestehende Test protokolliert weder die konkreten IDs noch den SHA-256 der Kopie oder die beiden CURRENT-Hashes. Er räumt die Fixture bei erfolgreichem Abschluss auf. |

Für numerische Datei-IDs und Artefakt-Hashes wäre ein separater Evidenzlauf in einer isolierten Fixture nötig. Zwischen den Phasen könnten jeweils `fsutil file queryfileid` und `Get-FileHash -Algorithm SHA256` für Original, Fremdkopie und CURRENT verwendet werden. Diese Messwerte sind kein Bestandteil des unveränderten CTest-Protokolls.

## Priorität weiterer Abbruchtests

| Priorität | Was prüfen | Vorhandene Infrastruktur und mögliche Erweiterung | Nachweise |
| --- | --- | --- | --- |
| 1 | Fehlendes Hauptjournal bei vorhandener Konfliktkopie. Einstieg und neue Schreibfreigabe getrennt bewerten. | Windows-CLI-Fixture und bestehender Kindprozessabbruch. Hauptjournal in der isolierten Fixture zur Seite umbenennen und prüfen, ob `recover` und `sync` blockieren. Diese Manipulation simuliert einen sichtbaren Zustand und belegt keinen Stromausfall. | Beide Exitcodes, Journalzustand, Anzahl und IDs der Artefakte, Ziel-ID und CURRENT-Hash |
| 2 | Exklusive Dateianlage ohne dauerhaft protokollierte Identität. Keine Adoption allein anhand des Namens. | Bestehendes Kindprozess- und Exitcode-Muster. Zusätzlicher Checkpoint zwischen erfolgreicher Anlage und Persistierung von `created`. | `reserved` ohne Objekt-ID, vorhandenes Artefakt, blockierte Recovery, unveränderte Hashes und IDs |
| 3 | Abbruch mitten im Schreiben. Keine Übernahme oder automatische Fertigstellung einer Teilkopie. | Kindprozess-Fixture und vorhandene Staging-Checkpoint-Struktur. Konfliktpfad mit deterministischem Schreibcheckpoint und Datei über mehrere Schreibblöcke ausstatten. | Beleg `created`, persistierte Objekt-ID, kürzerer Inhalt bzw. abweichender Hash, blockierte Recovery und Beibehaltung der Teilkopie |
| 4 | Abbruch zwischen `stage_ready` und `secured`. Ausschließlich Belegabschluss nach erneuter Bestätigung. | Vorhandenen Flush-Abbruchtest und Recovery-Aufruf wiederverwenden. Zusätzlicher Checkpoint unmittelbar nach der Persistierung von `stage_ready`; dann Recovery zweimal ausführen. | Journalzustände und Versuchszähler, dieselbe Datei-ID und derselbe Inhalt über beide Aufrufe, keine zusätzliche Kopie, unveränderte Ziel-ID und CURRENT |

Keine zusätzlichen Tests wurden implementiert.
