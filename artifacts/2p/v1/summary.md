# 2p | Stage A für lokale NTFS-Ziele

Die lokale Implementierung leitet eine geplante Windows-NTFS-Ersetzung
in eine Konfliktsicherung um. Der freigegebene neue Inhalt bleibt als
separate Kopie im geschützten Koordinator außerhalb beider Sync-Bäume.
Der angetroffene Zielname wird nicht verändert. Fremde Datei-IDs
werden auch bei gleichen Bytes als Konflikt behandelt. Unbekannte
Zustände können keine Snapshot-Fortschreibung auslösen.

Der Journalzustand unterscheidet Reservierung, exklusiv angelegte
Datei, verifizierte und geflushte Datei sowie gesicherte Konfliktkopie.
Nach einem Prozessabbruch kann der Lauf die Kopie anhand der vorher
journalisierten Datei-ID und der genehmigten Größe und SHA-256
bestätigen. Der Lauf bleibt zur manuellen Auflösung offen. Es gibt
keine automatische Zielmutation oder Bereinigung.

**Verifikation:** Linux Debug und Release wurden gebaut und die je
sieben CTest-Suites bestanden. Die Windows-x64-Cross-Builds in Debug
und Release waren erfolgreich. Beide NTFS-Abnahmetests wurden
in den Cross-Builds mitgebaut, jedoch nicht auf einem nativen
Windows-/NTFS-Host ausgeführt. Stage A ist damit implementiert,
für den produktiven Einsatz unter Windows aber noch nicht verifiziert.
UNC/SMB bleibt schreibgeschützt.

Pro Lauf wird zunächst nur die erste ausgewählte NTFS-Ersetzung
als Konflikt gesichert. Die übrigen Aktionen bleiben offen. Die
erste Implementierung bietet keine Freigabe zur Auflösung oder
Entsperrung des Journals. Bestätigte Datei-Flushes sind keine
Zusage, dass NTFS-Verzeichniseinträge einen Stromausfall überstehen.

[Implementierung und Wiederherstellung](implementation.md) ·
[Tests und Protokolle](test-results.md)
