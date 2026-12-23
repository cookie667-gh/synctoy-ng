# 2p.5 v2 | Nativer NTFS-Abbruchtest B

**NICHT AUSGEFÜHRT.** Der verfügbare Host läuft unter Linux x86-64 auf OverlayFS. Ein nativer Windows-/NTFS-Host war nicht erreichbar. Für diesen Auftrag wurden weder ein Build gestartet noch Tests ausgeführt. Es liegen kein Exitcode und keine neue Laufzeitausgabe vor.

Der vorhandene Test B ist ein Windows-Teilfall der CTest-Suite `sync_cli_tests`. Er erwartet einen Kindprozessabbruch mit Exitcode 73 nach dem Flush und prüft danach die Ablehnung eines gleichinhaltigen Fremdobjekts, die Bestätigung der ursprünglichen Kopie, das unveränderte Ziel und das unveränderte CURRENT. Der gemeldete native Lauf von Test A aus 2p.4 v7 liefert für diese Abbruchsequenz keinen Laufzeitbeleg.

Zuerst Test B mit dem bereits geprüften Windows-Quellstand nativ ausführen. Danach die fehlenden Abbruchpunkte zunächst mit deterministischen NTFS-Fixtures abdecken. [Aufruf, Prüfkriterien und priorisierte Testmatrix](native-test-report.md)
