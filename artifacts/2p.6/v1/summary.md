# 2p.6 v1 | SHA-256-Inhaltsprüfung

**Patchbasis** `e1987ddd931994e9a5bfaa645c82b753e1dd8251` auf GitHub `main`. Die Implementierung wurde in einem isolierten, nicht committeten Checkout erstellt. Der Veröffentlichungscommit enthält nur Patch, Prüfsumme und Bericht.

## Änderung und Sicherheitsverhalten

- Scanner und Ausführung verwenden die bestehende SHA-256-Implementierung in `execution_hash.cpp`. SHA-256 liest reguläre Dateien blockweise über die vorhandene handle-relative Öffnung. Datei-ID, Typ, Größe und Zeitmerkmale werden mit dem gelesenen Objekt abgeglichen. Der benannte Eintrag und die Elternkette werden nach dem Hashen erneut geprüft. Bei Lesefehlern oder inkonsistenter Beobachtung fehlen Digest und sichere Zustandsaussage. Die Scan-Diagnose nennt Pfad und Ursache. Symlinks und Reparse Points bleiben undurchsichtig.
- Snapshot v2 kodiert SHA-256 mit Flagbit 2 und 32 Rohbytes hinter den bisherigen optionalen Metadaten. CRC32C, Abschnittsstruktur und Budgets bleiben erhalten. V1 bleibt lesbar und enthält keine Digests. Dekodierte V1-Dateien behalten ihre Serialisierungskennung für vorhandene Journal-Nachweise. Die interne Inventar-Fingerprint-Kodierung bleibt kompatibel. Recovery verifiziert eine bereits sichtbare Veröffentlichung in deren gespeicherter Wire-Version.
- Die Preview vergleicht Inhalte mit den Baseline-Digests und erkennt übereinstimmende aktuelle Inhalte auch bei unterschiedlichen Zeitstempeln. Abweichende Inhalte ohne belastbare Baseline werden blockiert. Gleichinhaltige Dateien können nach vollständigen Scans und ausdrücklich bestätigter Snapshot-Veröffentlichung eine neue v2-Basis erhalten. Bei abweichenden Inhalten müssen die fehlenden historischen Daten zuerst durch manuelle Auflösung ersetzt werden. Die Ausführung vergleicht die Preview-Digests mit der live geprüften Inventarevidenz. Bestehende Modus-, Lösch- und Ausführungsgrenzen bleiben bestehen.

## Verifikation

Basis oben plus [Patch](sha256-content-verification.patch). Linux x86-64 nativ, GCC 14.2 und CMake/CTest 3.25.2. Jeder Linux-Build wurde mit `cmake -S . -B <Build> -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=<Debug|Release>`, `cmake --build <Build> --parallel 2` und `ctest --test-dir <Build> --output-on-failure --output-junit <Bericht>` geprüft.

| Umgebung | Build | Bestanden | Fehlgeschlagen | Übersprungen | Nicht ausgeführt |
| --- | --- | ---: | ---: | ---: | ---: |
| Linux Debug, vollständiges CTest | Erfolgreich | 7 | 0 | 0 | 0 |
| Linux Release, vollständiges CTest | Erfolgreich | 7 | 0 | 0 | 0 |
| Windows x64 Debug, LLVM-MinGW | Cross-Build erfolgreich | 0 | 0 | 0 | 9 |

In beiden Linux-Konfigurationen bestanden `execution_journal_tests`, `directory_scanner_tests`, `snapshot_tests`, `sync_preview_tests`, `preview_cli_tests`, `sync_cli_tests` und `snapshot_store_tests`. Abgedeckt sind Fehler beim Hashen, eine Änderung während des Hashens bei wiederhergestellter mtime, gleich große Dateien mit gleichen Zeiten und anderem Digest, die ein- und beidseitige Klassifikation, unabhängige v1/v2-Wire-Fixtures, fehlende oder abgeschnittene Digests sowie die verifizierte v1-Erneuerung und Wiederaufnahme einer sichtbaren v1-Veröffentlichung.

Unter Windows wurde nur gebaut und mittels `ctest -N` registriert. Die beiden zusätzlichen Windows-Suiten sind `ntfs_replacement_regression_tests` und `snapshot_store_unc_tests`. **MSVC, natives NTFS und SMB wurden nicht ausgeführt.** Vollständige lokale Lesevorgänge verursachen zusätzliche E/A, besonders bei großen oder über das Netzwerk erreichbaren Beständen. Die Prüfung stützt sich auf die Identitäts- und Metadatenmerkmale des jeweiligen Dateisystems und liefert keine atomare Momentaufnahme eines gesamten Verzeichnisbaums.

`git diff --check` und `git apply --check --whitespace=error` waren erfolgreich. Der Patch reproduzierte alle betroffenen Dateien bytegenau. [SHA-256-Datei](sha256-content-verification.patch.sha256)
