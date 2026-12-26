# 2p.5 v5 | NTFS-Recovery-Abbruchmatrix

Basis ist der verifizierte GitHub-`main`-Commit `26fe016fef094f0ff1e2558688c77f31a8581cb3`. Ein vorhandener sauberer Checkout wurde auf den Commit gesetzt. Der Check-out ist detached und es wurde kein Branch oder Worktree neu angelegt. Vorhandene Änderungen in den anderen Checkouts blieben erhalten. Die Implementierungs- und Teständerungen bleiben uncommittet. Separat veröffentlicht werden ausschließlich Patch, Prüfsumme und Bericht.

## Umsetzung

Die interne `ConflictStaging`-Schnittstelle bietet typisierte Checkpoints. Der bestehende Teil-Schreib-Hook `StagingFault` bleibt zuständig für den Abbruch nach dem ersten geschriebenen Block. Die Windows-Testexe beendet den Kindprozess mit `std::_Exit(73)`. Es gibt keinen Fault-Injection-Schalter in der Produktiv-CLI. Journalformat und Produktionsverhalten bleiben gleich.

Die vorhandene CLI-Matrix prüft zehn Fälle und verwendet isolierte Verzeichnisse je Phase. Die ersten fünf Fälle blockieren die Recovery. Die folgenden fünf bestätigen ausschließlich eine vollständige Kopie mit protokollierter Identität und korrektem Inhalt. Ein separater negativer Schritt innerhalb des Flush-Falls prüft die Ablehnung eines gleichinhaltigen Fremdobjekts und abweichender Bytes an der Originalidentität. Die Matrix prüft die Identität des fremden Zielobjekts, den zuvor verschobenen Originaleintrag, den Konfliktartefaktbestand sowie die Hashes von CURRENT und Basissnapshot. Sie verlangt, dass keine Generation 2 entsteht. Eine erneute Recovery nach `secured` darf den Beleg nicht ändern. Das Windows-Timeout für die erweiterte CLI-Suite beträgt 120 Sekunden.

| Abbruchpunkt | Erwarteter Beleg vor Wiederaufnahme | Erwartung |
| --- | --- | --- |
| Journal ohne Konfliktdatensatz | Kein Datensatz, keine Kopie | Blockiert |
| Reservierung gespeichert | `reserved`, keine Kopie | Blockiert |
| Datei angelegt, Identität ungespeichert | `reserved`, leere Datei | Blockiert |
| Identität gespeichert | `created`, leere Datei | Blockiert |
| Erster Schreibblock | `created`, Part vor vollständigem Inhalt | Blockiert |
| Daten geprüft und geflusht | `created`, vollständige Datei | Bestätigung möglich |
| Beleg `stage_ready` | `stage_ready`, vollständige Datei | Bestätigung möglich |
| Recovery-Versuch persistiert | `created`, Versuch 1 | Bestätigung möglich |
| Recovery-Flush abgeschlossen | `created`, Versuch 1 | Bestätigung möglich |
| Recovery-Beleg `stage_ready` | `stage_ready`, Versuch 1 | Bestätigung möglich |

## Verifikation

| Umgebung | Build | Bestanden | Fehlgeschlagen | Übersprungen | Nicht ausgeführt |
| --- | --- | ---: | ---: | ---: | ---: |
| Linux Debug, vollständiges CTest | Erfolgreich | 7 | 0 | 0 | 0 |
| Linux Release, vollständiges CTest | Erfolgreich | 7 | 0 | 0 | 0 |
| Windows x64 Debug, LLVM-MinGW | Cross-Build erfolgreich | 0 | 0 | 0 | 9 registrierte CTest-Suiten |

Die Windows-NTFS-Matrix ist Teil von `sync_cli_tests` und unter Linux nicht aktiv. Ihre zehn Fälle sind nativ noch nicht ausgeführt. Auch SMB wurde nicht ausgeführt. Für den nativen MSVC-Build ausführen: `ctest --test-dir <Buildordner> -C Debug -R '^sync_cli_tests$' --no-tests=error --output-on-failure --verbose`. Der Test simuliert einen Prozessabbruch, keinen Stromausfall.

`git diff --check` und `git apply --check --whitespace=error` waren erfolgreich. Anwendung auf den Basisdateien reproduzierte alle fünf Dateien bytegenau. [Patch](ntfs-recovery-crash-matrix.patch) · [SHA-256](ntfs-recovery-crash-matrix.patch.sha256)
