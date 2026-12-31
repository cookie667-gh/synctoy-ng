# 2p.7 v1 | Testbericht

Geprüft wurde der GitHub-`main`-Commit `e1987ddd931994e9a5bfaa645c82b753e1dd8251` mit dem verifizierten Benutzer-Wellenpatch und dem separaten 2p.7-Patch. Host war Linux x86-64. Verwendet wurden GCC für Linux und LLVM-MinGW für den Windows-x64-Cross-Build. Buildverzeichnisse und Rohprotokolle verbleiben lokal außerhalb des Quellcheckouts.

| Umgebung | Build | Bestanden | Fehlgeschlagen | Übersprungen | Nicht ausgeführt |
| --- | --- | ---: | ---: | ---: | ---: |
| Linux Debug, CTest vollständig | Erfolgreich | 7 | 0 | 0 | 0 |
| Linux Release, CTest vollständig | Erfolgreich | 7 | 0 | 0 | 0 |
| Windows x64 Debug, Cross-Build | Erfolgreich | 0 | 0 | 0 | 9 registrierte Suiten |

Linux-Suiten in beiden Konfigurationen: `execution_journal_tests`, `directory_scanner_tests`, `snapshot_tests`, `sync_preview_tests`, `preview_cli_tests`, `sync_cli_tests` und `snapshot_store_tests`.

Die Linux-CLI-Tests prüfen die Konfliktübersicht mit abweichenden Inhalten, vorhandener und fehlender Baseline sowie die Ablehnung eines Skip-Aufrufs ohne passenden offenen Konflikt. Der Nachweis vergleicht dabei den Hash des bestehenden Journals. Die native NTFS-Matrix enthält zusätzlich einen falschen Run-ID-Aufruf und ein Überspringen des richtigen Konflikts. Sie vergleicht weiterhin Journal, Artefakt-ID, Ziel-ID und Snapshot-Hashes. Diese Windows-Fälle, nativer MSVC und SMB wurden nicht ausgeführt. Die bisherigen Journal-, Orphan- und Abbruchtests aus dem Wellenpatch wurden beibehalten.

Tests eines mutierenden Auflösungsnachweises, der Wahl der Quell- oder Zielversion und der dazugehörigen Crash-/Recovery-Übergänge fehlen. Die Funktionen sind in diesem Teilstand nicht implementiert.
