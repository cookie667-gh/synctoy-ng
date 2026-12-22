# 2n.6 v1 | Eigenständiger Windows-Sperrtest

Dieses Verzeichnis enthält ein eigenständiges MSVC-x64-Projekt
für drei NTFS-Diagnosen. Produktionscode und Projekt-Build
wurden für 2n.6 nicht geändert.

- **TxF:** Transaktionales Schreibhandle, Lesehandle und
  nicht transaktionale Kontrolle. Konkurrenzoperationen einschließlich
  Replace durch ein gleichinhaltiges Fremdobjekt. Commit und Rollback
  werden getrennt erfasst.
- **Oplocks:** Moderne und klassische Typen sowie Verzeichnis- und
  kombinierte Oplocks. Der Test protokolliert Gewährung, Break, ACK
  und eigenen Rename bei gehaltenem Schutz.
- **Variante E:** Zwei handle-relative Renames ohne Replace.
  Die Messung erfasst Namenskollisionen, die sichtbare Lücke und
  Prozessabbruchzustände anhand der Datei-IDs.

**Verifikationsstand:** Native MSVC-x64-Builds und NTFS-Läufe in
Debug und Release stehen aus. Die verfügbare Cloud-Umgebung läuft
unter Linux x86-64. Für 2n.6 wurden keine Cross-Builds ausgeführt.
Das Programm ist noch nicht nativ verifiziert. Hier wird keinem
Kandidaten die geforderte Sicherheit zugeschrieben.
[Testergebnisse](test-results.md)

Die spätere native TxF-Laufmeldung und ihre technische Bewertung stehen
im separaten [TxF-Bericht](txf-failure-analysis.md). Die Angaben oben
beziehen sich auf den ursprünglichen Abschlussstand.

Lokale Ausgangsrevision `d52241ce57a4e00c50bb7b313af994fdb0bcf6fc`
mit den vorhandenen uncommitteten Projektänderungen.
Die Prüfsummen identifizieren die uncommitteten Diagnosequellen.

- `CMakeLists.txt` · SHA-256 `3a0827e573c9499e0983bd2ef4f533e1f5581be78870aaf326d8e57bf7cc0cae`
- `ntfs_lock_probe.cpp` · SHA-256 `c4ad0f5a78b9f4160f1892a079b7d9d9f65a564d327cc651589fb85f71f83bfa`

Dokumentation und Protokollstatus wurden zuerst veröffentlicht.
Die beiden eigenständigen Quelldateien folgten nach Freigabe im
separaten Commit `eeda22b`. Die Build- und Laufbefehle, Matrix und Auswertungsregeln sind
im Prüfdesign dokumentiert.
[Prüfdesign](test-design.md) · [Protokolle](logs/README.md)

**Empfehlung:** Zuerst das transaktionale Schreibhandle gegen
den Gleichinhalt-Replace prüfen. Der Fall unterscheidet einen
Schutz des Originalobjekts von einem Schutz des Zielnamens.
