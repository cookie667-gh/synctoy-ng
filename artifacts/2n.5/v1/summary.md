# 2n.5 v1 | Identitätsgebundene Ersetzung auf NTFS

**Ergebnis: offen, Windows-Ersetzung bleibt blockiert.** Für gewöhnliche
Benutzerverzeichnisse ist im aktuellen Win32/NTFS-Pfad kein unterstützter
atomarer Austausch mit erwarteter Ziel-Datei-ID nachgewiesen. Mit dem
bisherigen Ziel-Guard scheitert auch die eigene Ersetzung. Ein Guard mit
`FILE_SHARE_DELETE` lässt nachweislich eine fremde Namensänderung zu.

Die neue Prüfung grenzt zwei Kandidaten ein. Handle-Caching-Oplocks können
einzelne Fremdoperationen bis zur Bestätigung eines Bruchs zurückhalten.
Daraus folgt keine dokumentierte Ausnahme für unseren Rename vom anderen
Dateistream. TxF bietet mit einem **transaktionalen Schreibhandle** eine
andere Sperrwirkung. Ob sie auch den Zielnamen gegen die entscheidenden
konkurrierenden NTFS-Operationen bindet, ist offen. Die API hat zudem
keine belastbare langfristige Plattformzusage.
[Lösungsbewertung](solution-analysis.md)

**Variante E** vermeidet mit zwei No-Replace-Renames das Überschreiben
einer zwischenzeitlich belegten Zielposition, sofern der erste Rename
wirklich das geschützte Original verwendet. Zwischen den beiden
Renames kann der Zielname fehlen. Die Variante erfüllt damit das
verbindliche Kriterium des atomaren Austauschs nicht. Die
Konkurrenz- und Recovery-Fälle sind getrennt dokumentiert. Native
Ergebnisse für E stehen aus.

## Herkunft und Status

- Lokaler Basiscommit `d52241ce57a4e00c50bb7b313af994fdb0bcf6fc`,
  mit vorhandenen uncommitteten Änderungen bis 2n.2.
- Lokale SHA-256 von `src/snapshot_store.cpp`
  `e4773f7545109e7bb2ab1732110ba47158f41fa6857bebce8360e16be4cf8358`.
- Lokale SHA-256 von `tests/execution_journal_tests.cpp`
  `504a79c273d56bf390699e46230b687483e203dc4d62bc684a6bdc523b4f53b6`.
- Analysehost Linux 6.18.64 x86-64. Ein nativer Windows-/MSVC-x64-Host
  war für diesen Lauf nicht zugänglich. Der veröffentlichte Arbeitsbranch
  enthält Berichte und Transfermaterial. Die Windows-Verifikation
  benötigt den vollständigen 2m–2n.2-Arbeitsstand.

| Prüfung | Debug | Release |
| --- | --- | --- |
| Nativer MSVC-x64-Projektbuild | Nicht ausgeführt | Nicht ausgeführt |
| Vollständige native CTest-Suite | Nicht ausgeführt | Nicht ausgeführt |
| Gezielte native NTFS-Regressionssuite | Nicht ausgeführt | Nicht ausgeführt |
| Neue Oplock- und TxF-Zwei-Prozess-Messungen | Nicht ausgeführt | Nicht ausgeführt |
| Variante E, Konkurrenz und Recovery | Nicht ausgeführt | Nicht ausgeführt |
| Linux, LLVM-MinGW und UNC/SMB | Nicht ausgeführt | Nicht ausgeführt |

Die vorhandenen A/B/C-Messungen sind historische Evidenz. A und B
erlaubten den eigenen Rename. B ließ zusätzlich eine fremde Namensänderung
zu. C meldete `STATUS_SHARING_VIOLATION` (`0xC0000043`, Win32 32) für
den eigenen Rename und den konkurrierenden Rename-Versuch im
Konkurrenzlauf.
[Historische NTFS-Messungen](../../2n.2/v1/logs/historical-ntfs-abc-excerpts.log)

Die nächste Prüfung ist der native Zwei-Prozess-Versuch für das
transaktionale Schreibhandle mit gehaltenem Elternschutz und einem
POSIX-Rename als Gegenprobe. Die Testmatrix legt Ablauf und
Auswertung fest. Neue native Messwerte und erfolgreiche Build- oder
Testläufe liegen für 2n.5 noch nicht vor.
[Testmatrix und Build-Befehle](test-matrix.md) · [Protokollstatus](logs/README.md)
