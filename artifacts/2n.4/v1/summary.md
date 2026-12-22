# 2n.4 v1 | Windows-NTFS-Ersetzung

**Ergebnis: blockiert.** Keine untersuchte Variante konnte im
bestehenden Desktop-Prozessmodell atomar ersetzen und zugleich
nachweislich verhindern, dass ein konkurrierender Prozess den
geprüften Zielnamen zwischen Prüfung und Austausch verändert.
Produktionscode und Tests bleiben unverändert.

Der Ziel-Guard ohne `FILE_SHARE_DELETE` verhindert in der nativen
Messung sowohl die eigene als auch die konkurrierende Ersetzung.
Mit Löschfreigabe funktionieren beide. Die geprüften Rename-APIs
nehmen für das Ziel nur einen Namen, keine erwartete Datei-ID
entgegen. Datei-IDs, Rechecks und Verzeichnis-Oplocks schließen
diese Lücke nicht.

Die konkrete Architektur für eine spätere Prüfung ist ein opt-in
verwalteter lokaler NTFS-Zielbaum mit separater Ausführungsidentität
und exklusiven Mutationsrechten. Für bestehende frei beschreibbare
Benutzerverzeichnisse wäre stattdessen ein vom Dateisystem
durchgesetztes identitätsbedingtes Replace erforderlich. Die
Technikbewertung erläutert die Annahmen, Alternativen und
Abnahmetests. [Lösungsbewertung](solution-analysis.md)

## Herkunft und Verifikation

Geprüfter lokaler HEAD `d52241ce57a4e00c50bb7b313af994fdb0bcf6fc`
mit den vorhandenen uncommitteten 2m–2n.2-Änderungen.
`src/snapshot_store.cpp` hat SHA-256
`e4773f7545109e7bb2ab1732110ba47158f41fa6857bebce8360e16be4cf8358`.
Der vorherige veröffentlichte Bericht ist
[2n.3](../../2n.3/v1/summary.md).

| Prüfung | Debug | Release |
| --- | --- | --- |
| Nativer Produktionspfad, bisherigen Meldungen zufolge | Win32 32 | Win32 32 |
| Neue native MSVC-x64-Builds und CTest-Läufe | Nicht ausgeführt | Nicht ausgeführt |
| Linux- und LLVM-MinGW-Cross-Builds für 2n.4 | Nicht wiederholt | Nicht wiederholt |

Der bestandene native NTFS-Regressionslauf ist ein bereits gemeldeter
Nachweis des sicheren Ablehnungsfalls. Er wurde in dieser Sitzung nicht
erneut ausgeführt und belegt keine erfolgreiche Produktionsersetzung.
Der verfügbare Host ist Linux 6.18.64 x86-64. UNC/SMB war nicht Gegenstand
einer Änderung und wurde nicht getestet. Es gibt keine neuen nativen
Protokolle. [Protokollstatus](logs/README.md)

Das Abschlusskriterium bleibt offen. Erst ein nachgewiesener
Schutzmechanismus und erfolgreiche native Debug- und Release-Läufe
können die beiden Produktionsfehler als behoben ausweisen.
