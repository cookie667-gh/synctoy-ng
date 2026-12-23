# Ergebnisse 2p.4

| Prüfschritt | Debug | Release |
| --- | --- | --- |
| Native MSVC-x64-Konfiguration und vollständiger Build | Nicht gestartet | Nicht gestartet |
| A · `ntfs_replacement_regression_tests` | Nicht ausgeführt | Nicht ausgeführt |
| B · `sync_cli_tests` mit beabsichtigtem Kindprozess-Exitcode 73 | Nicht ausgeführt | Nicht ausgeführt |
| Vollständige lokale CTest-Suite | 0 ausgeführt, 8 ausstehend | 0 ausgeführt, 8 ausstehend |
| `snapshot_store_unc_tests` | Vom Lauf explizit ausgeschlossen | Vom Lauf explizit ausgeschlossen |

Für 2p.4 liegen keine nativen Exitcodes, Laufzeiten, Compilerwarnungen, Build- oder CTest-Protokolle vor. Die Protokolle in diesem Verzeichnis erfassen ausschließlich die durchgeführten Host- und Quellprüfungen. Die 2p.3-Ergebnisse zu Linux und Windows-Cross-Builds bleiben separat dokumentiert. [Verfügbare Protokolle](logs/) · [2p.3-Testergebnisse](../../2p.3/v1/test-results.md)

## Erwartete Nachweise

- **A** erfordert einen erfolgreichen CTest-Aufruf und die Ausgabe `PASS: Stage A foreign same-content target`. Die Tests prüfen unter anderem den unabhängigen Austausch gegen ein byte-identisches Objekt mit anderer Datei-ID, den Erhalt dieses Objekts, die separate Konfliktkopie und die unveränderte Basisgeneration.
- **B** erfordert einen erfolgreichen CTest-Aufruf und die Ausgabe `PASS: Stage A crash after flush`. Die Tests verlangen den Kindprozess-Exitcode 73 am vorgesehenen Abbruchpunkt sowie erfolgreiche Identitäts- und Inhaltsprüfungen. Das Szenario prüft außerdem die Abweisung einer gleichinhaltigen Kopie mit anderer Datei-ID, die Wiedererkennung des richtigen Artefakts, den Erhalt des Ziels und den unveränderten CURRENT-Marker.
- Der vollständige Lauf erwartet je Konfiguration `directory_scanner_tests`, `execution_journal_tests`, `ntfs_replacement_regression_tests`, `preview_cli_tests`, `snapshot_store_tests`, `snapshot_tests`, `sync_cli_tests` und `sync_preview_tests`.
