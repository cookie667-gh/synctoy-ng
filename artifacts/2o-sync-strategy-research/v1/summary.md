# 2o | Konflikte, Datenerhalt und Dateiaustausch

**Entscheidung:** Auf gemeinsam beschreibbaren Zielen soll SyncToy NG
eine vorhandene Datei nur mit einem nachgewiesenen identitätsbedingten
Austausch ersetzen. Bis dahin bleibt bei einem blockierten Austausch
der Zielname unangetastet. Eine aus der geprüften Quelle vollständig
erstellte Konfliktkopie bleibt separat erhalten. Die reguläre
Synchronisationsbasis wird für einen ungelösten Konflikt nicht
fortgeschrieben.

| Programm | Konflikt und Datenerhalt | Aussage zur Identitätsbindung |
| --- | --- | --- |
| FreeFileSync | Vergleich mit letztem gemeinsamen Zustand, richtungsabhängige Konflikte, optionale Versionierung. | Der geprüfte native Pfad kann das bisherige Ziel entfernen oder archivieren und danach die Stage umbenennen. Seine Existenzprüfung ist vom Rename getrennt. |
| rsync | Gerichtete Übertragung mit temporärer Datei, Übertragungsprüfung und optionalem Backup. | Der abschließende Rename adressiert einen Namen. Backup, Transferprüfung und temporäre Datei erzwingen keine erwartete Ziel-ID. |
| Microsoft SyncToy 2.1 | Historischer Zustand, Vorschau, nummerierte Konfliktdateien und standardmäßig Papierkorb für alte Dateien. | Die Hilfe dokumentiert die Benutzerfunktionen. Paket- und Assemblymetadaten belegen die beteiligten Komponenten. Eine atomare Bindung an die erwartete Ziel-ID ergibt sich daraus nicht. |

[Quellenvergleich und eigene Beobachtungen](comparison.md)

**Stufe A:** Die vorhandene Vorschau, Freigabe und das Journal um einen
expliziten Konfliktzustand mit einem zugeordneten Artefakt ergänzen.
Bei Abweichung oder fehlender sicherer Ersetzungsfunktion ausschließlich
im geschützten Artefaktbereich schreiben. Neue Namen in einem
Synchronisationsbaum sind nur mit geprüfter No-Replace-Operation
zulässig. Auf SMB bleibt der Zielbaum im ersten Schritt schreibgeschützt.

**Stufe B:** Eine plattformseitig durchgesetzte Bindung des Zielnamens
an die freigegebene Objektidentität prüfen. Der eigene Linux-Versuch
bestätigte, dass `RENAME_EXCHANGE` einen inzwischen eingesetzten
Eintrag austauscht. `RENAME_NOREPLACE` hat die Namenskollision
abgewiesen. Es gab keinen Anwendungslauf von FreeFileSync, rsync oder
SyncToy und keinen neuen NTFS- oder SMB-Test.

[Architektur, Implementierungsplan und offene Fragen](security-concept.md)

**Nächster Entwicklungsschritt:** Einen einzigen durchgehenden
Windows-NTFS-Fall spezifizieren und umsetzen, in dem eine geplante
Ersetzung blockiert wird, die fertige neue Version im lokalen
Konfliktspeicher bleibt und die vorhandene Zieldatei unverändert
bleibt. Zwei Abnahmetests zuerst vorsehen. Der Fremdprozess belegt den
Zielnamen mit einer byte-identischen Datei anderer ID. Ein zweiter Test
bricht nach dem dauerhaften Speichern der Konfliktkopie, aber vor dem
letzten Journal-Update ab.
