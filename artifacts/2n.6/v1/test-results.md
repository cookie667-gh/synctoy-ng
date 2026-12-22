# 2n.6 v1 | Testergebnisse

| Prüfung | Debug | Release |
| --- | --- | --- |
| Eigenständiger nativer MSVC-x64-Build | Nicht ausgeführt | Nicht ausgeführt |
| TxF-Matrix und Wiederholung der Konkurrenzfälle | Nicht ausgeführt | Nicht ausgeführt |
| Oplock-Matrix und Wiederholung der Konkurrenzfälle | Nicht ausgeführt | Nicht ausgeführt |
| Variante E und Prozessabbruch | Nicht ausgeführt | Nicht ausgeführt |
| Linux- oder Windows-Cross-Builds | Nicht ausgeführt | Nicht ausgeführt |

Die Cloud-Umgebung stellt keinen nativen Windows-Host mit MSVC x64
und lokalem NTFS bereit. API-Verfügbarkeit, Sharing-Konflikte und
erfolgreiche oder ungeeignete Fälle können für 2n.6 deshalb noch
nicht als Messergebnis ausgewiesen werden. Frühere A/B/C-Messungen
sind Referenzwerte aus einem anderen Testprogramm.
[Historische Daten](../../2n.2/v1/logs/historical-ntfs-abc-excerpts.log)

Der C++-Syntaxcheck mit installiertem LLVM-MinGW-Frontend und
Windows-Headern (`-std=c++20 -fsyntax-only -Wall -Wextra`) endete
mit Exitcode 0 ohne Diagnose. Für diese Prüfung wurden ausschließlich
die MSVC-Architektur- und Versionsmakros als Ersatzwerte gesetzt.
Es erfolgten keine Codegenerierung, kein Linken und keine Ausführung.
Der MSVC-Build und die native API-Semantik bleiben unverifiziert.
