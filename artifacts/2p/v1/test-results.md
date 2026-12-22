# 2p | Verifikation

Getestet wurde der lokale Arbeitsstand auf Basis von `d52241c` mit
den bereits vorhandenen Änderungen plus den lokalen Stage-A-Quellen
und Tests. Der verfügbare Host war Linux x86-64. Ein nativer
Windows-/MSVC-x64-Host und ein ausführbares Windows-Testlaufziel
standen für diesen Lauf nicht zur Verfügung.

| Umgebung | Build | Tests |
| --- | --- | --- |
| Linux Debug, GCC | Erfolgreich | 7 von 7 CTest-Suites ausgeführt und bestanden |
| Linux Release, GCC | Erfolgreich | 7 von 7 CTest-Suites ausgeführt und bestanden |
| Windows x64 Debug, LLVM-MinGW | Erfolgreich cross-kompiliert und gelinkt | 9 Suites registriert, keine ausgeführt |
| Windows x64 Release, LLVM-MinGW | Erfolgreich cross-kompiliert und gelinkt | 9 Suites registriert, keine ausgeführt |
| Windows NTFS / MSVC x64, Debug und Release | Nicht ausgeführt | Nicht ausgeführt |
| UNC/SMB | Keine Schreibfreigabe | Nicht ausgeführt |

Linux führte den Journalformat-Test tatsächlich aus. Er liest
einen v9-Stand, prüft v10-Roundtrips und blockiert die Veröffentlichung
aus einem Konfliktlauf. Die übrigen Linux-Tests, einschließlich
der bisherigen Linux-Austausch-, Härtungs- und Recovery-Fälle,
wurden ebenfalls ausgeführt.

## Verbindliche Abnahmetests

| Fall | Testeintrag | Nativer Status |
| --- | --- | --- |
| A · Byte-identisches Fremdobjekt | `ntfs_replacement_regression_tests`. Ein unabhängiger Prozess belegt das Ziel nach der Freigabe. Der Test prüft die fremde ID, die getrennte Kopie, das bisherige Original und den unveränderten CURRENT-Marker. | Gebaut und registriert. Native Ausführung ausstehend. |
| B · Prozessabbruch nach Flush | `sync_cli_tests`. Ein Kindprozess beendet sich unmittelbar nach verifizierter, geflushter Kopie, vor dem Ready-Beleg. Die Wiederaufnahme weist zuerst eine gleichinhaltige Fremd-ID am Artefaktnamen ab und bestätigt anschließend das geprüfte Artefakt. | Gebaut und registriert. Native Ausführung ausstehend. |

Rückgabecodes für die ausgeführten Konfigurationen, Builds und
Linux-CTest-Läufe waren 0. Vollständige Konsolenprotokolle der
abschließenden Läufe befinden sich in `logs/`. Die Windows-
`discovery`-Protokolle sind ausschließlich `ctest -N`-Ausgaben.

- Linux Debug · [Configure](logs/linux-debug-configure.log) · [Build](logs/linux-debug-build.log) · [CTest](logs/linux-debug-ctest.log)
- Linux Release · [Configure](logs/linux-release-configure.log) · [Build](logs/linux-release-build.log) · [CTest](logs/linux-release-ctest.log)
- Windows-Cross Debug · [Configure](logs/windows-debug-configure.log) · [Build](logs/windows-debug-build.log) · [Registrierung](logs/windows-debug-discovery.log)
- Windows-Cross Release · [Configure](logs/windows-release-configure.log) · [Build](logs/windows-release-build.log) · [Registrierung](logs/windows-release-discovery.log)

Die nativen Befehle stehen in der [Implementierungsbeschreibung](implementation.md).

Die veröffentlichten Protokolle haben normalisierte Zeilenenden und
keinen nachgestellten Leerraum. Die lokalen Rohprotokolle bleiben erhalten.
