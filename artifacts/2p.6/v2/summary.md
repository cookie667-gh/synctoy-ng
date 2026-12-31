# 2p.6 v2 | Mutation während der SHA-256-Ermittlung

Der Patch betrifft ausschließlich `tests/directory_scanner_tests.cpp`. Basis ist `e1987ddd931994e9a5bfaa645c82b753e1dd8251` mit angewendetem [2p.6-v1-Patch](../v1/sha256-content-verification.patch). Die Anwendung auf die rekonstruierte v1-Testdatei reproduzierte die v2-Datei bytegenau.

Der Scan-Fault-Callback greift exakt einmal nach dem ersten gelesenen Hash-Block für `race.txt) ein. Linux ändert das bestehende Objekt. Windows ersetzt den Namen durch ein separat vorbereitetes, gleich großes Objekt mit anderen Bytes. Die Testdatei erhält anschließend ihren ursprünglichen Last-Write-Zeitstempel. Der Windows-Lesehandle erlaubt Rename und verweigert Schreib-Sharing. Damit prüft Windows die Erkennung über die Objektidentität bei unveränderter Größe und Zeit, während Linux die Änderung am bestehenden Objekt abdeckt. Der Test verlangt für die veränderte Datei einen fehlenden Digest und `ScanEntryState::unknown`. Eine Geschwisterdatei muss weiterhin erfolgreich gehasht werden. Es gibt keine Änderungen an Produktion oder Abhängigkeiten.

| Umgebung | Build | Bestanden | Fehlgeschlagen | Übersprungen | Nicht ausgeführt |
| --- | --- | ---: | ---: | ---: | ---: |
| Linux Debug, vollständiges CTest | Erfolgreich | 7 | 0 | 0 | 0 |
| Linux Release, vollständiges CTest | Erfolgreich | 7 | 0 | 0 | 0 |
| Windows x64 Debug, LLVM-MinGW | Cross-Build erfolgreich | 0 | 0 | 0 | 9 |
| Windows x64 MSVC Debug und Release | Nicht ausgeführt | 0 | 0 | 0 | Vollständige Suites ausstehend |

In beiden Linux-CTest-Protokollen meldete `directory_scanner_tests` ausdrücklich den Mutationstest als bestanden. Die PowerShell-/MSVC- und UNC-/SMB-Pfade wurden in der Linux-Umgebung nicht ausgeführt. Es gibt keinen nativen Nachweis für die Windows-Variante. Für die spätere native Prüfung die vollständige Suite mit ausführlicher CTest-Ausgabe in Debug und Release ausführen und den Share über `SYNCTOY_TEST_UNC_STORE_ROOT` konfigurieren.

[Patch](windows-hash-mutation-test.patch) · [SHA-256-Datei](windows-hash-mutation-test.patch.sha256)
