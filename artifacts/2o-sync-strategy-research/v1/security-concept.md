# 2o | Sicherheitskonzept für SyncToy NG

## Ausgangslage

Geprüft wurde der Cloud-Arbeitsstand auf Basis von `d52241c` mit
vorhandenen lokalen Änderungen, insbesondere die Ausführungs- und
Vorschaudokumentation sowie die Installationspfade in
`src/snapshot_store.cpp`. Die veröffentlichten 2n.6-Berichte wurden
separat herangezogen.

Die Vorschau verwendet die letzte veröffentlichte Generation als
Basis für beide Seiten. Sie behandelt gleichzeitige Änderungen,
gleichzeitige Neuanlagen und Änderung gegen Löschung als Konflikte.
Abwesenheit zählt nur mit vollständigem Scan als Löschung. Die
Ausführungsfreigabe bindet Wurzeln und Objekte anhand ihrer IDs.
Die Ausführung hält ein dauerhaftes Journal, erstellt Stage und
unabhängiges Backup und schreibt die neue Basis erst nach verifizierter
Ausführung und Prüfung beider Inventare. Die Koordinatorsperre gilt
für teilnehmende SyncToy-NG-Prozesse derselben Sperrdomäne.
UNC/SMB ist im aktuellen Stand für mutierende Ausführung ausgeschlossen.

Der lokale Linux-Code tauscht mit `RENAME_EXCHANGE` und bewahrt
den verdrängten Eintrag neben einer unabhängigen Sicherung auf. Die
Bestätigung der verdrängten Identität erfolgt nach dem Systemaufruf.
Die Projektdokumentation beschränkt diese Annahme auf kontrollierte
Bäume und kooperierende Schreiber. NTFS verwendet den geschützten
Rename-Pfad. Nativ verweigert dieser Guard auch den eigenen Austausch.
TxF hat im gemeldeten 2n.6-Lauf einen Fremd-Rename blockiert, aber der
eigene Austausch scheiterte. Ein erneuter Inhaltsvergleich kann
eine vorher veränderte Zielbindung nicht absichern.
Die Projektdokumente `docs/sync-preview.md` und
`docs/execution-journal.md` wurden im lokalen Arbeitsstand geprüft.
[Veröffentlichte TxF-Nachuntersuchung](https://github.com/cookie667-gh/synctoy-ng/blob/4ca55a6678ebbeae387c5828f1ed0b7860e3565d/artifacts/2n.6/v1/txf-failure-analysis.md)

## Stufe A · Erhalten und Konflikt sichtbar machen

Die strikte Eigenschaft „kein fremdes Objekt überschreiben“ ist
bereits in Stufe A erreichbar, wenn der konfliktträchtige **alte
Name nicht verändert** wird. Stufe A auf gemeinsam beschreibbaren
Zielen bietet deshalb einen Erhaltungsmodus. Eine freigegebene
Ersetzung wird als blockiert protokolliert und kann eine Konfliktkopie
erzeugen. Auch eine bestandene letzte Prüfung des alten Ziels ändert
den Modus erst, wenn die Plattform die Bindung in Stufe B belegt.

1. **Freigabe binden.** Gemeinsame Basisgeneration, Paar, Wurzel- und
   Elternidentitäten, relativen Namen, Objekttyp und erwartete Datei-ID
   zusammen erfassen. ID mit Volume- bzw. Serverkontext bewerten.
   Bei NTFS die vollständige ID aus dem geöffneten Handle, auf POSIX
   mindestens Dateisystem- und Inode-Zuordnung im verifizierten
   Namensraum verwenden. Ein lebender Originalhandle hilft gegen
   Verwechslung und ID-Wiederverwendung, bindet den Namen aber nicht.
   Ein freigegebener Inhaltsdigest schützt gegen Änderung am selben
   Objekt, ersetzt die Identitätsprüfung nicht. Unbekannte
   Beobachtung, Reparse Points, unerwartete Typen und mehrdeutige
   Namensauflösung blockieren mutierende Aktionen.
2. **Neue Daten separat sichern.** Einen benutzerspezifisch
   geschützten lokalen Artefaktbereich unter der vorhandenen
   Koordinatordomäne vorsehen. Außerhalb beider Sync-Bäume und
   auf ausdrücklich freigegebenem Pfad. Pro Lauf und Aktion
   einen eindeutigen Namen exklusiv anlegen. Aus dem geprüften
   Quellhandle vollständig kopieren, erwartete Länge und
   Inhaltsdigest bestätigen und Daten vor dem
   `stage_ready`-Journalzustand plattformspezifisch sichern.
   Bei fehlender eindeutiger Quellversion eine möglicherweise
   unvollständige Kopie nicht als vollständige Konfliktkopie
   deklarieren.
3. **Original bestimmen und erhalten.** Den Zielnamen vor
   der Entscheidung erneut über den geprüften Elternpfad öffnen
   und Typ, Datei-ID und freigegebenen Inhalt vergleichen.
   Besteht das Original noch, verbleibt es am Ort. Eine unabhängige
   Kopie der genehmigten Originalbytes kann für manuelle Auflösung
   gehalten werden, sofern diese Bytes aus dem bestätigten
   Originalhandle oder aus einer zuvor verifizierten Sicherung
   verfügbar sind. Der Inhalt eines inzwischen fremden Objekts
   darf niemals als Originalbeleg dienen. Hat ein anderer Prozess
   das Original bereits entfernt und existiert keine Sicherung,
   kann SyncToy NG diese Version nicht nachträglich erhalten.
   Dies ist ein eigener, sichtbarer Konfliktstatus.
4. **Konflikt dauerhaft protokollieren.** Erwarteten und beobachteten
   Zustand, Grund, Run-/Aktions-ID, Basisgeneration, Plattformfehler
   und verifizierte Artefakt-IDs erfassen. Mindestens unterscheiden
   zwischen geänderten Bytes derselben Datei, fremder ID auch bei
   gleichen Bytes, verschwundenem Original, gesperrtem oder
   nicht eindeutig lesbarem Ziel und fehlender Ersetzungsgarantie.
   Unerwartete Objekte verbleiben am ursprünglichen Pfad.
   Namenskonflikte im Artefaktbereich führen zu einem neuen exklusiv
   gewählten Namen oder einem Abbruch. Das Journal schreibt den
   tatsächlich verwendeten Namen fest.
5. **Manuelle Auflösung ermöglichen.** Die Oberfläche zeigt beide
   Versionen und ihre Herkunft. Export in einen neuen Namen erfolgt
   nur mit No-Replace oder in einen exklusiv angelegten
   Artefaktplatz. Keine Umbenennung des alten Ziels aus dem Weg,
   kein Lösch- oder Replace-Fallback. Eine spätere Auflösung benötigt
   erneuten Scan und neue Freigabe. Für die erste Umsetzung bleibt die
   bisherige gemeinsame Basisgeneration bei einem Konflikt erhalten.
   Ein Lauf mit teilweise bereits angewandten anderen Aktionen
   darf erst nach expliziter Auflösung und erneuter
   Ergebnisprüfung die Basis fortschreiben. Entsprechend muss
   die Anzeige bereits ausgeführte Aktionen von offenen
   Konflikten unterscheiden.
6. **Absturz und Wiederaufnahme abdecken.** Vor dem ersten
   Schreiben die Absicht und die zugeordnete Lauf-/Aktions-ID
   dauerhaft journalisieren. Nach exklusiver Erstellung Objekt-ID
   erfassen, nach vollständigem Schreiben und Flush die verifizierte
   Stage als bereit quittieren und dann den Konfliktstatus
   abschließen. Nach Abbruch vorhandene Artefakte zuerst über
   Identität und Inhalt bestätigen. Eine geänderte ID, ein
   fehlender Beleg oder ein unklarer Flush-Zustand bleibt offen.
   Weder ein abweichendes Objekt noch eine nur anhand des
   Dateinamens bekannte Kopie automatisch löschen. Kein
   automatisches Zurückrollen am Zielpfad. Prozessabbruch und
   Stromausfall getrennt dokumentieren. NTFS-Verzeichniseinträge
   haben im bestehenden Projekt keine zugesicherte
   Stromausfallsicherheit.

**Plattformregel.** Eine echte Neuanlage im Synchronisationsbaum
darf nur durch eine nachgewiesene No-Replace-Operation an einem
geprüften Elternhandle erfolgen. Ein `stat/exists` vor
gewöhnlichem Rename genügt nicht. Stufe A legt nicht
übertragbare Versionen standardmäßig im geschützten lokalen
Speicher ab. Auf SMB bleiben Vorschau und lokale Konfliktkopie
möglich, sofern die Quelle geprüft lesbar ist. Kein Remote-Write
und keine Übernahme lokaler NTFS-/POSIX-Garantien. Auf einem
anderen lokalen Dateisystem ohne verifizierte No-Replace-,
Identitäts- oder Durability-Eigenschaften ebenfalls konservativ
bleiben.

## Konkreter Implementierungsplan für Stufe A

| Schritt | Änderung | Abnahme |
| --- | --- | --- |
| 1. Operation und Richtlinie | Konfliktartefakt im Plan/Ergebnis als eigene Aktion oder expliziten Status modellieren. Auf einem gemeinsam beschreibbaren Ziel die geplante Ersetzung vor der Mutation in diesen Pfad lenken. Zielbaum-Löschungen und Umbenennungen im Erhaltungspfad ausschließen. | Vorschau kennzeichnet die betroffene Version, Grund und Artefaktziel. Fehlende Fähigkeit löst keinen stillen Fallback aus. |
| 2. Lokaler Konfliktspeicher | Vorhandene Staging-, Handle-, Identitäts- und Inhaltsprüfung nutzen. Exklusive Artefakte für neue und verfügbare genehmigte alte Version verwalten. Keine generelle Präfix-Ausnahme im Scan. Artefaktverzeichnis bewusst außerhalb der Wurzeln. | Gleichzeitige Reservierung, voller Datenträger, gesperrte Daten, Teilkopie, Zielname im letzten Moment belegt, ursprüngliche Datei mit identischem Inhalt durch Fremd-ID ersetzt. Original und Fremdobjekt werden durch den Konfliktpfad nicht verändert. |
| 3. Journal und Wiederaufnahme | Neue Konfliktzustände bzw. einen versionierten Artefakteintrag entwerfen. Zustand und Snapshot-Generation getrennt halten. Falls das Journalformat erweitert wird, bisherige Leser und Migration explizit testen. | Abbruch vor Erstellung, nach Erstellung, nach Daten-Flush, nach `stage_ready` und vor/ nach Konfliktquittung. Wiederholung desselben Laufs dupliziert keine bestätigten Artefakte. Unklarer Zustand behält die Kopien und blockiert die Basisfortschreibung. |
| 4. Sichtbarkeit und manuelle Auflösung | Bericht mit erwarteter/beobachteter ID, Herkunft, Grund, Versionen und Pfad. Sicheren Export und erneute Freigabe vor jeder Mutation vorsehen. | Falsche Generation, gleicher Inhalt bei fremder ID, unbekannter Pfad und gelöschtes Original sind unterscheidbar. Keine automatische Konfliktauflösung oder Löschung. |
| 5. Freigabematrix | Zuerst lokaler NTFS-Fall und Linux-Regressionen. Bei späterer SMB-Freigabe konkrete Client-/Server-Dateisystemkombination gesondert testen. | Bei SMB insbesondere Verbindungsabbruch und Wiederanmeldung, Freigabewechsel, IDs/Leases über zwei Clients und Sichtbarkeit der Protokollquittungen prüfen. SMB-Tests erweitern allein keine Schreibfreigabe. |

Tests beziehen sich auf eigene temporäre Fixtures. Für Persistenz
müssen stufenweise Abbruchpunkte und eindeutige Journalaussagen
definiert werden. Die hier beschriebenen neuen Tests wurden
noch nicht angelegt.

## Stufe B · Atomar an die Ziel-ID gebundener Austausch

Erforderlich ist entweder eine atomare Bedingung
`(Volume, Eltern-ID, Zielname) zeigt noch auf erwartete Datei-ID`
im selben Dateisystemvorgang oder eine vom Betriebssystem
durchgesetzte Sperre, die diese Zuordnung vom Prüfen bis zum
Austausch unveränderbar hält. Erfolg muss die neue Version installieren,
Abweichung darf keine bestehende Datei umhängen oder überschreiben.

- **Linux:** `RENAME_NOREPLACE` prüft Abwesenheit atomar.
  `RENAME_EXCHANGE` tauscht zwei aktuell aufgelöste Namen. Der
  andere Eintrag bleibt erhalten, kann aber das fremde Objekt
  sein. Die spätere Prüfung und ein möglicher Rücktausch schließen
  das Fenster nicht. Ob ein kontrollierter Baum als separater
  Betriebsmodus den Schreibschutz ausreichend durchsetzt, muss
  gegen gleichberechtigte Prozesse und bereits offene Handles
  geprüft werden. Besitzer- und Modusprüfungen allein schließen
  diese Konkurrenten nicht aus.
- **NTFS:** Die geprüften Rename- und Replace-Schnittstellen bieten
  keine erwartete Ziel-ID. Ein Guard ohne Delete-Sharing hat den
  Austausch im normalen Pfad mit Win32 32 verweigert. Delete-Sharing
  lässt laut bisheriger Messung konkurrierende Namensänderungen
  zu. Die Oplock- und TxF-Untersuchungen liefern keine Freigabe.
  Eine getrennte OS-Identität mit exklusiven Namespace-Rechten
  wäre eine andere Architektur. Dazu müssten Schreib-, Rename-,
  Lösch-, Eltern- und ACL-Änderungsrechte sowie Alt-Handles
  nachvollziehbar ausgeschlossen werden.
- **SMB:** Ein Standard-Rename kann Ersetzen erlauben oder bei
  Kollision abbrechen. Der dokumentierte Request trägt keine
  erwartete Ziel-ID. Clientseitige Prüfungen und nachgelagerte
  Netzwerkantworten ergeben keinen serverseitigen bedingten
  Austausch. Als offene Option bleibt ein verwalteter
  Server-Namensraum mit nachgewiesener exklusiver Mutation oder
  eine dokumentiert atomare Server-Operation für denselben
  Invarianten.

Offen bleiben insbesondere die verfügbaren atomaren Operationen je
Ziel-Dateisystem, die Bindung nach Rename und Wiederanmeldung
(inklusive ID-Wiederverwendung), die Wirkung präexistierender
Handles und zweiter Clients, Crash-Dauerhaftigkeit der Ziel- und
Journaleinträge sowie der Umfang eines verwalteten Namensraums.
Ein Kandidat muss Fremdobjekte mit gleichen Bytes, Austausch
von Elternverzeichnissen, Hardlinks, Reparse Points und
Ersetzungsversuche unmittelbar vor dem Commit abdecken.
[Linux `renameat2`](https://man7.org/linux/man-pages/man2/rename.2.html) ·
[Windows-Rename-Klassen](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information) ·
[SMB2-Rename-Felder](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fscc/52aa0b70-8094-4971-862d-79793f41e6a8)
