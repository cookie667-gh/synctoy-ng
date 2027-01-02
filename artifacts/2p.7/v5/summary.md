# 2p.7 v5 – NTFS-Machbarkeitsprototyp

Ausgangsbasis `ef5b6be74aff23f0a55c7f50399ea1c2fdd0da33` auf `codex/2c1-unc-smb-tests`. Der eigenständige Prüfstand verwendet einen frisch bereitgestellten NTFS-Testbaum, SID-getrennte Prozesse, kontrollierte Barrieren, Datei-ID-Belege und genau einen relativen Rename auf dem erfolgreichen Pfad. Er prüft konkurrierende Opens und Namensänderungen, eine gleichinhaltige Datei anderer Identität, einen parallelen Leser, gezielte Prozessabbrüche, bestehende Handles und Mappings sowie Hardlinks und Reparse Points. Seine Ergebnisse bleiben unabhängig vom produktiven SyncToy-NG-Verhalten.

## Tatsächlich ausgeführt

| Prüfung | Status | Exitcode |
| --- | --- | --- |
| LLVM-MinGW Windows x64, Cross-Build mit Warnungen als Fehler | PASS | 0 |
| PowerShell-7-Syntaxparser auf Linux | PASS | 0 |
| Native Plattformwache weist Linux ab | PASS | 1 erwartet |
| Windows PowerShell 5.1, MSVC-x64-Konfiguration | NOT RUN | — |
| MSVC-x64-Build Debug und Release | 2 NOT RUN | — |
| Sieben native NTFS-Fälle pro Konfiguration | 14 NOT RUN | — |

**Linux-Prüfungen:** 3 PASS, 0 FAIL, 0 SKIP, 0 NOT RUN. **Native Prüfungen einschließlich Konfiguration und Builds:** 0 PASS, 0 FAIL, 0 SKIP, 17 NOT RUN. Der Cross-Build belegt die Übersetzbarkeit mit LLVM-MinGW. Es gab keinen nativen Windows-Host mit zwei lokalen Testkonten. Die früheren sechs v3-Läufe betreffen einen anderen Prüfstand und wurden hier nicht mitgezählt. [Protokolle](logs/) · [Prüfsummen](SHA256SUMS.txt)

## Bewertung

Windows dokumentiert Zugriffsprüfungen für die angeforderten Rechte und die Rename-Optionen. Die zeitliche Exklusivität des konkreten ACL-Profils, der eigene Austausch bei offenen Leser-Handles und die Gegenproben sind noch nativ zu bestätigen. Der Ansatz ist ein Kandidat für einen späteren Recovery-Prototyp. Die Freigabe dafür hängt von den nativen v5-Ergebnissen und der Prüfung der dokumentierten Grenzen ab. Vollständiger Neustart, persistente Transaktionsbelege, Snapshot-Veröffentlichung, Stromausfall und SMB sind separat zu untersuchen. [Architektur](architecture.md) · [Native Testanleitung](windows-test.md)
