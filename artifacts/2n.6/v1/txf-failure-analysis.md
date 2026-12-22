# TxF-Nachuntersuchung zu 2n.6

**Ergebnis.** TxF hat im gemeldeten Lauf einen konkurrierenden Rename
abgewehrt. Der eigene Austausch scheiterte vor dem Commit. Das im Test
offen gehaltene Zielhandle ist die stärkste Erklärung für
`ERROR_ACCESS_DENIED`. Ein nativer Kontrolllauf muss diese Ursache
noch isolieren. Für den allgemeinen SyncToy-NG-Pfad bleibt bedingte
Ersetzung auf gemeinsam beschreibbaren Zielen gesperrt.

## Vorliegende Evidenz

Für Debug und Release wurde dieselbe Folge gemeldet. Die Rohprotokolle
dieser Läufe lagen für diese Nachuntersuchung nicht vor.

| Schritt | Gemeldetes Ergebnis |
| --- | --- |
| `CreateTransaction` | Erfolgreich |
| Transaktionales Öffnen des Ziels | Erfolgreich |
| Konkurrierender Rename | `STATUS_TRANSACTIONAL_CONFLICT` (`0xC0190001`) |
| `MoveFileTransactedW` mit `MOVEFILE_REPLACE_EXISTING` | `ERROR_ACCESS_DENIED` (Win32 5) |
| Rollback | Erfolgreich |

Die Analyse gleicht die gemeldeten Ergebnisse mit dem veröffentlichten
Teststand `eeda22b7b7c32c2a7ef1945d6185a502d29bc092` und der
Microsoft-Dokumentation ab. Es gab keinen neuen Build oder Testlauf.
Ein abgewehrter Fremd-Rename allein weist nicht nach, dass TxF sowohl
die Zielidentität schützt als auch den eigenen Austausch zulässt.
[Testimplementierung](https://github.com/cookie667-gh/synctoy-ng/blob/eeda22b7b7c32c2a7ef1945d6185a502d29bc092/artifacts/2n.6/v1/ntfs_lock_probe.cpp#L740)

## Fehlerursache und Rechte

Der Schreibtest öffnet das Ziel mit `GENERIC_READ | GENERIC_WRITE`
und `FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE`, prüft
seine Datei-ID und hält das Handle bis nach Commit oder Rollback offen.
Die Stage-Datei wurde zuvor gewöhnlich angelegt. Im TxF-Zweig bleibt
kein gewöhnliches Schreibhandle auf der Stage offen. Der Rename selbst
erhält beide Pfade und das Transaktionshandle. Die gewöhnliche
Erstellung der Stage vor Transaktionsbeginn ist daher kein erkennbarer
Fehler im Testaufbau. Ein noch offenes, inkompatibles Stage-Handle wäre
ein gesonderter Fall.
[MoveFileTransactedW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefiletransactedw)

Die klassische Rename-Semantik kann ein bereits offen gehaltenes
Ersetzungsziel ablehnen. Die Microsoft-Dateisystemspezifikation nennt
für ein offenes Ziel ohne passenden Oplock-Fall ausdrücklich
`STATUS_ACCESS_DENIED`. Delete-Sharing erlaubt kompatible
DELETE-Öffnungen. Es garantiert nicht, dass die klassische
Rename-Operation ein offenes Ziel ersetzt. Die dokumentierte
POSIX-Ausnahme für `FileRenameInformationEx` lässt sich über
`MoveFileTransactedW` nicht als Flag anfordern. Win32-Code 5 allein
zeigt nicht, ob die Ablehnung im Rename oder schon in einem
vorgelagerten Open bzw. einer Rechteprüfung erfolgte.
[Rename-Regeln](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information) ·
[Microsoft-Dateisystemspezifikation](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fsa/87f86c9b-6c2a-4803-84b7-131a74a434fa)

Der handlebasierte Rename braucht `DELETE` auf der Quelle und die
passenden Verzeichnisrechte zum Anlegen des Zieleintrags. Für das
Entfernen eines vorhandenen Ziels sind `DELETE` am Ziel oder
`FILE_DELETE_CHILD` am Elternverzeichnis relevant. Die Share-Modi
müssen mit sämtlichen bestehenden Handles kompatibel sein. TxF-Sperren
wirken zusätzlich. `GENERIC_WRITE` am bereits geöffneten Ziel weist
die erforderliche Rename- oder Löschautorisierung nicht nach.
[Dateizugriffsrechte](https://learn.microsoft.com/en-us/windows/win32/fileio/file-security-and-access-rights) ·
[TxF-Sperrregeln](https://learn.microsoft.com/en-us/windows/win32/fileio/txf-basic-concepts)

## Vorgeschlagene native Kontrollen

1. **Ohne zweiten Prozess** dieselbe transaktionale Umbenennung
   zunächst auf einen freien Namen testen, dann auf ein vorhandenes
   geschlossenes Ziel und schließlich mit gehaltenem TxF-Schreibhandle
   auf dem vorhandenen Ziel. Alle sonstigen Rechte, Share-Modi,
   Attribute und das Volume konstant halten. Wenn nur der dritte Fall
   fehlschlägt, ist der Einfluss des Zielhandles isoliert. Ein
   Process-Monitor-Trace kann die abgelehnte Operation eingrenzen.
   [Process Monitor](https://learn.microsoft.com/en-us/sysinternals/downloads/procmon)
2. Falls der gehaltene Handle den Unterschied macht, in einer separaten
   Fixture den Handle schließen und die Transaktion aktiv lassen.
   Vor dem eigenen Rename den Fremdprozess freigeben. Er soll eine
   Datei mit denselben Bytes und anderer Datei-ID einsetzen. Jede
   erfolgreiche Namensänderung vor dem Commit oder ungeklärte
   Namensbindung verwirft den Ansatz. Keine Schutzgarantie aus dem
   bloßen Schließen des Handles ableiten.
3. Falls die Ablehnung offen bleibt, die vorhandene Stage mit
   `CreateFileTransactedW(OPEN_EXISTING)` und `DELETE` innerhalb
   derselben Transaktion öffnen und `SetFileInformationByHandle`
   mit `FileRenameInfo` getrennt prüfen. Microsoft dokumentiert
   diese Informationsklasse als transaktional. Sie enthält keine
   erwartete Ziel-ID und verspricht keine POSIX-Ausnahme. Commit und
   Rollback mit innerer und äußerer Sicht auf die Datei-IDs prüfen.
   [SetFileInformationByHandle](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-setfileinformationbyhandle)

## Eignung der Alternativen

| Ansatz | Bewertung für SyncToy NG |
| --- | --- |
| `ReplaceFileW` | Für Backup und Metadatenübernahme gebräuchlich. Nimmt einen Zielnamen und keine erwartete Ziel-ID. Ein vorgelagerter ID-Check bleibt zeitlich getrennt. Der dokumentierte interne DELETE-Open kollidiert mit einem Guard ohne Delete-Sharing. Microsoft dokumentiert partielle Fehlerzustände, daher ist die gesamte API-Operation keine uneingeschränkte Alles-oder-nichts-Zusage. |
| Windows Installer | Rollback für verwaltete Installationen. Keine bedingte Ersetzung anhand der Identität einer beliebigen Datei in einem gemeinsam beschreibbaren Ordner. |
| ESE und SQL Server FILESTREAM | Datenbanktransaktionen schützen vom jeweiligen System verwaltete Daten. Eine Datenbanktransaktion über SyncToy-Metadaten schützt den externen Zielnamen nicht. FILESTREAM über SMB betrifft SQL-verwaltete BLOBs. |

[ReplaceFileW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-replacefilew) ·
[Microsofts TxF-Alternativen](https://learn.microsoft.com/en-us/windows/win32/fileio/deprecation-of-txf) ·
[SQL Server FILESTREAM](https://learn.microsoft.com/en-us/sql/relational-databases/blob/filestream-sql-server)

`OpenFileById` bindet ein Handle an ein Objekt. Der handlebasierte
Rename bindet dieses Handle an die Quelle, verwendet für das Ziel aber
einen Namen. Auch der dokumentierte SMB2-Rename bietet
`ReplaceIfExists` ohne erwartete Ziel-ID. Die Supporttabelle von
`MoveFileTransactedW` führt SMB 3.0 und ReFS als nicht unterstützt.
Ein tragfähiger allgemeiner Ansatz braucht entweder eine dateisystem-
oder serverseitige Prüfung der erwarteten Ziel-ID am Austauschpunkt
oder einen durch das Betriebssystem exklusiv verwalteten Zielordner.
[OpenFileById](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-openfilebyid) ·
[SMB-Rename-Format](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fscc/52aa0b70-8094-4971-862d-79793f41e6a8) ·
[TxF-Plattformgrenzen](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefiletransactedw)

**Empfehlung:** Den ersten Kontrolltest einmal nativ ausführen, um den
Fehler einzuordnen. TxF nicht als allgemeines Produkt-Backend einplanen.
Für gemeinsam beschreibbare Ziele bedingte Ersetzung gesperrt lassen.
Eine separat unter einem freien Namen angelegte Konfliktkopie kann
den neuen Inhalt erhalten und die Entscheidung offenlassen.
