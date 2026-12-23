# Stage A · Quellcode-Transfer

Der Patch wurde inzwischen aus der freigegebenen Basis in den
Arbeitsbranch integriert. Die folgenden Details dokumentieren
den ursprünglichen Transferstand.
[2p.3-Integrationsbericht](../../../2p.3/v1/summary.md)

`stage-a-2p.patch` enthält den isolierten Code- und Test-Diff von
Arbeitspaket 2p. Er ändert sieben Dateien.

| Dateien | Inhalt |
| --- | --- |
| `include/synctoy/execution_journal.h`, `src/execution_journal.cpp` | Konfliktzustände, Journalformat und Wiederherstellungsbelege |
| `src/execution_staging.h`, `src/snapshot_store.cpp` | Geschützte lokale NTFS-Konfliktkopie, Identitäts- und Inhaltsprüfung sowie Wiederaufnahme |
| `src/main.cpp` | CLI-Bestätigung, Anzeige und Aufruf des Konfliktpfads |
| `tests/execution_journal_tests.cpp`, `tests/sync_cli_tests.cmake` | Journalformat-Test und beide NTFS-Abnahmetests |

SHA-256 des Patches
`3eb6432a9c7c833ccd1cb34f0da112b3eb7e0e3f19bf6761207134431008577f`.

Der Remote-Arbeitsbranch vor Veröffentlichung (`49f4051`) enthält
den älteren Ausführungs-, Staging- und Recovery-Quellstand nicht.
Schon `git apply --check` meldet fehlende Journal-, Staging- und
Testdateien sowie abweichende Kontexte in `src/main.cpp` und
`src/snapshot_store.cpp`. Deshalb wird 2p hier als Transferpatch
veröffentlicht. Für eine direkte Integration auf dem Branch muss
zuerst die ältere Basis veröffentlicht werden. Der Patch enthält
keine Änderungen aus dieser Basis, keine Build-Dateien und keine
anderen lokalen Arbeitspakete.

Der passende Referenzstand wurde aus `1047948` mit dem vorhandenen
vollständigen Transferpatch `2n.2-from-1047948.patch` (auf Quell- und
Testdateien beschränkt) und dem vorhandenen Assertion-Patch
`2n.2-assertion-fix.patch` rekonstruiert. Die Prüfsummen von
`src/snapshot_store.cpp` und `tests/execution_journal_tests.cpp`
stimmen vor 2p mit den veröffentlichten 2n.5-Prüfsummen überein.
[Referenz-Prüfsummen aus 2n.5](../../../2n.5/v1/summary.md)

Auf einem bereits vorbereiteten Checkout mit diesem Stand zuerst
`pre-2p-sha256.txt` gegen die sieben Eingabedateien prüfen (LF).
Dann aus der Projektwurzel `git apply --check <Pfad-zum-Patch>`
und bei Erfolg `git apply <Pfad-zum-Patch>` ausführen. Nach dem
Einspielen waren alle 29 Quell- und Testdateien des [2p.1-Manifests](../../../2p.1/v1/source-sha256.json)
bytegenau gleich dem zuvor geprüften Stage-A-Arbeitsstand.

Die [2p-Protokolle](../test-results.md) belegen je 7 bestandene
Linux-Suites in Debug und Release sowie zwei erfolgreiche
Windows-x64-Cross-Builds. Native MSVC-x64-/NTFS-Läufe beider
Abnahmetests sind weiterhin ausstehend.
