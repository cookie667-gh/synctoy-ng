# SyncToy-NG 2p.5 – v4

## Änderung
Ein verwaistes `.synctoy-conflict-*`-Artefakt ohne zugehöriges
EXECUTION.journal blockiert jetzt den Start einer neuen Synchronisation.
Das gilt auch für den Recovery-only-Einstieg.

Die Erkennung erfolgt handle-basiert über die Einträge des geöffneten
Coordinator-Verzeichnisses. Bei Enumerierungsfehlern wird geschlossen
abgebrochen. Das Konfliktartefakt selbst wird nicht verändert.

## Regressionstest
`test_ntfs_orphan_conflict_copy_blocks_new_run`

Der Test prüft beide Einstiegspfade und kontrolliert, dass Identität
und Inhalt des Konfliktartefakts unverändert bleiben und kein neues
Journal angelegt wird.

## Verifikation
Native Windows-/NTFS-Umgebung.
Patch-Prüfung, Build und vollständiger CTest-Lauf erfolgreich.
Ergebnis vom Nutzer bestätigt.

Patch-SHA256:
`0c77c18f679ba9716c6b95b4de54c3a6dce909fbfae29997c168f8d561ea75fe`

## Native Windows-Verifikation

Umgebung: Windows / NTFS, CMake-Build `build-ntfs`.
UNC-Testziel: `\\192.168.178.22\share`

Vollständiger CTest-Lauf:
- 9 von 9 Tests bestanden
- 0 fehlgeschlagen
- 0 übersprungen
- Laufzeit: 21,58 Sekunden

Insbesondere:
- `execution_journal_tests`: Passed
- `ntfs_replacement_regression_tests`: Passed
- `snapshot_store_tests`: Passed
- `snapshot_store_unc_tests`: Passed

Der UNC/SMB-Test wurde mit gesetztem `SYNCTOY_TEST_UNC_STORE_ROOT` tatsächlich ausgeführt und bestanden.
