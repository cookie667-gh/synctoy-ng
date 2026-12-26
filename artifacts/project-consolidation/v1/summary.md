# Projektkonsolidierung

Stand: 2026-12-26. `git fetch origin` aktualisierte `origin/codex/2c1-unc-smb-tests` auf `0d06568`. `main` (`7fab9f7`) war Vorfahr; `main` wurde per Fast-Forward auf `0d06568` gebracht. Die lokalen Implementierungsdateien und Runner-Basis waren inhaltlich bereits identisch mit diesem Branch. Lokale Dokumentations- und Ergebnisergänzungen wurden anschließend wieder eingearbeitet.

## Integrierte Inhalte

- Snapshot Store, Execution Journal, Hashing, Staging, Recovery/Konfliktbehandlung, Sync Preview und CLI samt CMake- und Testintegration.
- Development Runner V2 und Entwicklungs-/Ergebnisdokumentation.
- 2n.6-, 2n.7-, 2p.5- und Entwicklungsplan-Artefakte aus dem Quellstand; identische Dateien waren bereits auf dem aktualisierten Integrationsbranch vorhanden.
- Lokale Ergänzungen in `README.md`, `docs/snapshot-format.md`, `docs/snapshot-store.md` und `docs/development-runner.md`.
- `.gitignore` enthält `build*/` und `/out/dev-runner/`.

## Sicherung lokaler Änderungen

Vor dem Fast-Forward wurde der vollständige lokale Diff und eine Kopie aller lokalen Zusatzdateien gesichert unter `out/consolidation-preserve-20261226-135839/`. Untracked Dateien, die bereits auf dem Remote-Branch lagen, wurden reversibel aus dem Weg verschoben und danach durch den Fast-Forward ersetzt. Lokale Ergänzungen wurden aus der Sicherung wieder eingearbeitet.

`debug-snapshot-store.log`, `release-snapshot-store.log` und `out/integration-audit/` blieben lokal und sind nicht Teil des Commits. Build-Verzeichnisse liegen unter ignoriertem `build/` und wurden nicht übernommen.

## Quellenabgleich

| Quelle | Stand | Auswahl |
| --- | --- | --- |
| `synctoy-ng-2n1` | `1047948` | Store, Preview und frühe Journal-/Recovery-Basis verglichen |
| `synctoy-ng-2n6` | `eeda22b` | ältere Store-Implementierung und NTFS-Proben ausgewertet |
| `synctoy-ng-2p5-artifacts` | `9fa74e9` | 2p.5-Artefakte ausgewertet |
| `synctoy-ng-2p5-native` | `7e91db6` | native Recovery-/NTFS-Korrekturen und Ergebnisse ausgewertet |
| `synctoy-ng-native-verify-2m-2` | ohne Git-Revision | älterer Store-/Teststand; Build-Ausgaben nicht kopiert |
| `synctoy-ng-runner` | `0d06568` | vollständiger integrierter Store/Journal/Preview-/CLI-/Runner-Stand |

## Verifikation

Umgebung: Windows x64, Visual Studio 18 2026 / MSVC 19.50.35729, CMake 4.4.4, Windows SDK 10.0.26100. Konfigurationen getrennt mit `VsDevCmd.bat -no_logo -arch=x64 -host_arch=x64` und angehobener Ausführung, da der vorherige eingeschränkte Prozess an `FileTracker` mit `E_ACCESSDENIED` scheiterte.

Ausgeführte Befehle (jeweils `Debug` und `Release`):

```powershell
cmake -S . -B build/consolidation-elevated-debug -G 'Visual Studio 18 2026' -A x64 -DCMAKE_GENERATOR_INSTANCE='C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools' -DBUILD_TESTING=ON -DSYNCTOY_ENABLE_INTEGRATION_TESTS=OFF
cmake --build build/consolidation-elevated-debug --config Debug --parallel
ctest --test-dir build/consolidation-elevated-debug -C Debug --output-on-failure --output-junit artifacts/project-consolidation/v1/logs/debug-ctest-elevated.xml
```

Für Release wurden dieselben Befehle mit `release` und `Release` verwendet. Alle Configure-, Build- und CTest-Exitcodes waren 0. Vollständige Configure-, Build- und CTest-Logs sowie JUnit-Berichte verbleiben lokal unter `artifacts/project-consolidation/v1/logs/`; sie werden gemäß Vorgabe nicht gestaged oder veröffentlicht. Die Testergebnisse und Counts sind in diesem Bericht festgehalten.

| CTest-Suite | Debug | Release |
| --- | --- | --- |
| `execution_journal_tests` | bestanden | bestanden |
| `ntfs_replacement_regression_tests` | bestanden | bestanden |
| `directory_scanner_tests` | bestanden | bestanden |
| `snapshot_tests` | bestanden | bestanden |
| `sync_preview_tests` | bestanden | bestanden |
| `preview_cli_tests` | bestanden | bestanden |
| `sync_cli_tests` | bestanden | bestanden |
| `snapshot_store_tests` | bestanden | bestanden |
| `snapshot_store_unc_tests` | bestanden, tatsächlich ausgeführt | bestanden, tatsächlich ausgeführt |

Je Konfiguration: 9 bestanden, 0 fehlgeschlagen, 0 übersprungen, 0 nicht ausgeführt. CTest-Exitcode 0. Native Windows-/NTFS-Regressions- und UNC/SMB-Tests wurden in dieser Umgebung tatsächlich ausgeführt; der UNC-Test war nicht übersprungen.

Buildwarnungen: je Konfiguration 12× MSVC `C4834` in `tests/execution_journal_tests.cpp` (ignorierter Rückgabewert einer `[[nodiscard]]`-Funktion). Keine Buildfehler.

Die vorherigen Configure-Ausgaben aus der eingeschränkten Ausführung bleiben als `debug-configure.log` und `release-configure.log` dokumentiert. Der Fehler war durch den eingeschränkten Prozesskontext bedingt; mit angehobener Ausführung konfigurierte MSBuild den Compiler erfolgreich.

## Git-Stand

Getesteter Implementierungsstand: `0d06568`. Branchname lokal: `main`; der lokale Branch wurde per Fast-Forward auf `origin/codex/2c1-unc-smb-tests` gebracht. Lokale README-/Dokumentations-/Ergebnisergänzungen stehen für den autorisierten Commit und Push auf den bestehenden Remote-Branch bereit. Root-Logs und Auditberichte bleiben untracked und werden nicht veröffentlicht.
