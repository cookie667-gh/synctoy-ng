# 2n.4 v1 | Lösungsbewertung für atomaren NTFS-Zielaustausch

## Sicherheitsvertrag

Zwischen der letzten akzeptierten Prüfung und der atomaren Operation muss
die Bindung **Volume, Elternverzeichnis-ID, Zielname → genehmigte Datei-ID**
geschützt bleiben. Die Operation muss die verifizierte Staging-Datei
ausschließlich anstelle dieses Ziels installieren oder ohne Austausch
abbrechen. Typ, genehmigter Inhalt und Elternkette bleiben Vorbedingungen.
Eine fremde ID ist auch bei gleichen Bytes fremd. Eine nachträgliche
Prüfung kann einen bereits eingetretenen falschen Austausch nicht heilen.

Das Bedrohungsmodell umfasst gewöhnliche konkurrierende Prozesse mit
denselben Benutzerrechten wie die Desktop-CLI. Ein nur von SyncToy
verwendetes Protokoll kann solche Prozesse nicht zur Zusammenarbeit
zwingen. Ein separat autorisierter Systemadministrator oder der Kernel
liegt außerhalb dieser Anwendungsgrenze.

## Befund am Ersetzungs- und Recovery-Pfad

`src/main.cpp` delegiert Ersetzungen an
`ExecutionJournalSession::replace_file()`. `ExecutionStaging::install()`
bereitet die neue Datei und die unabhängige Sicherung vor, prüft die
Sicherung und schreibt die Absicht dauerhaft. `perform_installation()`
öffnet die Verzeichniskette handle-relativ, weist Reparse Points und
Remote-Volumes zurück und prüft Eltern, Ziel, Stage und Backup erneut.

| Handle im kritischen Abschnitt | Gewünschter Zugriff | Sharing |
| --- | --- | --- |
| Geprüfte Verzeichniskette | `FILE_LIST_DIRECTORY \| FILE_READ_ATTRIBUTES` | Read und Write |
| Zielattribute | `FILE_READ_ATTRIBUTES` | Read, Write und Delete |
| Gehaltener Zielleser | `FILE_READ_DATA \| FILE_READ_ATTRIBUTES` | Read und Delete |
| Zusätzlicher Ziel-Guard aus `ReOpenFile` | `GENERIC_READ` | Read |
| Verifizierte Stage | `GENERIC_READ \| GENERIC_WRITE \| DELETE` | Read |
| Geöffnete Stage bei Recovery | `GENERIC_READ \| DELETE` | Read |

Beim Austausch ruft `windows_rename()` `NtSetInformationFile` mit
`FileRenameInformationEx` (65), den Flags `0x03`, dem Stage-Handle sowie
dem geschützten Elternhandle und Zielnamen auf. Der zusätzliche Ziel-Guard
bleibt offen. Die historischen nativen Messungen zeigen das Ergebnis am
Systemaufruf.

| Fall | Eigener Austausch | Konkurrenzaustausch mit POSIX-Flags |
| --- | --- | --- |
| A, ohne zusätzlichen Ziel-Guard | `STATUS_SUCCESS` | `STATUS_SUCCESS`, fremde Ziel-ID |
| B, zusätzlicher Guard mit Read und Delete | `STATUS_SUCCESS` | `STATUS_SUCCESS`, fremde Ziel-ID |
| C, zusätzlicher Guard mit Read | `0xc0000043`, Win32 32 | `0xc0000043`, Win32 32 |

Die Konkurrenzversuche liefen getrennt vom eigenen Austausch. Sie zeigen,
dass ein gültiges Originalhandle und geschützte Elternhandles in B den
Zielnamen nicht schützen. Unter C bleibt in der gemessenen Konfiguration
das Original am Ziel. Die ursprüngliche Win32-Diagnose und der
Recovery-Test kommen aus getrennten Nachweisen. Der bestandene
Refusal-Test beweist den korrekten Fehler- und Schutzpfad, aber keinen
erfolgreichen Produktionsaustausch. [Native A/B/C-Messwerte](https://github.com/cookie667-gh/synctoy-ng/blob/df899932d3acb8e2f8db3f11273f82143f7ff917/artifacts/2n.2/v1/logs/historical-ntfs-abc-excerpts.log)

Bei einer Ablehnung ab dem Rename-Aufruf wird der Versuch als
`uncertain` protokolliert. Die Stage und die unabhängige Sicherung
bleiben der Wiederherstellung zugeordnet. Die CLI publiziert aus dem
abgebrochenen Lauf keinen neuen Snapshot. Andere bereits abgeschlossene
Operationen desselben Laufs können bestehen bleiben. Recovery prüft
Journal, ursprüngliche Generation, IDs und Inhalte. Eine bestätigte
Wiederholung einer nur vorbereiteten Ersetzung benutzt denselben
geschützten Rename und kann erneut mit Fehler 32 enden.

## Kandidaten im Vergleich

| Ansatz und Funktionsprinzip | Sicherheitsnachweis und Race | Backup und Recovery | Windows, NTFS, SMB und Aufwand |
| --- | --- | --- | --- |
| NT-Rename sowie `SetFileInformationByHandle` mit Rename-Information. Stage als Quelle, Ziel relativ zum Elternhandle. | Die dokumentierten Strukturen übergeben keinen erwarteten Ziel-ID-Wert. Der Schutz der Quelle und der Eltern bindet den Zielnamen nicht. Ohne Löschfreigabe scheitert der gemessene Rename. Löschfreigabe allein verliert den Namensschutz. | Bestehendes Staging und Journal passen zum atomaren Namenswechsel, schließen aber die fehlende Vorbedingung in der API nicht. | Lokales NTFS ist der betrachtete Pfad. Die Win32-Variante ändert diese Anforderung nicht. Niedriger Codeaufwand, keine sichere Lösung. SMB bleibt außerhalb des Schreibpfads. |
| `MoveFileExW` oder `ReplaceFileW`. Letzteres kann einen Backup-Pfad entgegennehmen. | Beide adressieren das Ziel per Name ohne erwartete ID. `ReplaceFileW` öffnet das Ziel mit `DELETE`, was mit dem gehaltenen Guard kollidiert. Ein Wechsel der API verleiht keine Berechtigung für genau das vorher geprüfte Objekt. | Dokumentierte Teilfehler von `ReplaceFileW` können Dateien unter unterschiedlichen Namen zurücklassen. Ein API-Backup ersetzt die bereits verifizierte, journalgebundene Sicherung nicht. | Win32-APIs sind verfügbar. Die benötigte NTFS-Eigenschaft ist nicht belegt. Ein Redirector oder Server würde die Identitätsfrage nicht beheben. Geringer Aufrufaufwand, zusätzlicher Recovery-Aufwand. |
| `OpenFileById`, Handle-Duplikat, erneute Abfrage oder Änderungsmeldung. | Ein ID-Open und ein dupliziertes Handle halten ein Objekt fest. Ein Name wird dadurch nicht als Vorbedingung an den späteren Rename gebunden. Recheck und Watcher verkürzen oder erkennen einen Race, verhindern ihn aber nicht. | Fehlersignale können den Lauf blockieren. Nach einem falschen Austausch ersetzen sie keine vorbeugende Garantie. | Für Dateisysteme mit stabilen IDs nützlich zur Verifikation. SMB-Identitäten hängen vom Server ab. Geringer Aufwand, allein unzureichend. |
| Normaler Helferprozess, Mutex, `LockFileEx` oder reservierter Sentinel. | Ein zweiter Prozess mit gleichem Token hat keine exklusive Autorität über den Zielnamen. Byte-Range-Sperren schützen keinen Verzeichniseintrag. Mutex und Sentinel koordinieren nur Teilnehmer des Protokolls. | Koordination bleibt für Journal und Publikation sinnvoll. Sie schützt nicht vor fremden Mutationen am Dateinamen. | Einfach, lokal oder kooperativ über Netzwerk einsetzbar. Keine Grundlage für diesen Sicherheitsvertrag. |
| Verzeichnis- oder Datei-Oplock einschließlich Break-Acknowledgement. | Der Directory-Break bei Änderung eines Eintrags ist laut Microsoft nur ein Hinweis. Der Break beim Umbenennen des Verzeichnisses selbst ist ein anderer Fall. Datei-Oplocks und Schlüssel koordinieren Handle-/Stream-Zugriffe. Für einen fremden und einen eigenen Stage-zu-Ziel-Rename wurde keine dokumentierte, getestete Unterscheidung nachgewiesen, die beide Fälle korrekt serialisiert. Break, Freigabe und erneute Namensprüfung sind allein kein atomarer Vergleich. | Ein Break-Handling müsste vor dem Austausch sicher abbrechen und dürfte weder verhungern noch beim eigenen Austausch hängen. Keine Änderung der Recovery-Regeln auf Basis eines ungeprüften Oplocks. | Oplocks existieren lokal und in SMB, mit unterschiedlichen Bedingungen. Hoher Nachweisaufwand. Für diesen Einsatz theoretischer Kandidat, keine belegte Garantie. |
| Transacted NTFS. Ziel innerhalb derselben Transaktion als Schreiber binden und vor dem transaktionalen Rename erneut prüfen. | Microsoft dokumentiert echte Sperren gegen externe Änderungen an transaktional gesperrten Dateien und Read-Committed-Semantik. Read-Committed allein hält einen zuvor gelesenen Namen nicht fest. Für die Kombination aus Zielbindung, eigener Ersetzung, konkurrierendem POSIX-Rename und Commit wurde im Projekt kein Nachweis geführt. | Transaktions-Commit und vorhandener Journal-/Snapshot-Commit sind getrennte Grenzen. Zustand und Artefakte müssten nach Absturz neu abgeglichen werden. | Microsoft empfiehlt Alternativen, da TxF in künftigen Windows-Versionen fehlen kann. `MoveFileTransactedW` dokumentiert fehlende TxF-Unterstützung auf SMB 3.0. Hoher Aufwand, kein tragfähiger Standardbackend. |
| Original per eigenem Handle in Quarantäne verschieben, danach Stage exklusiv installieren. Alternativ direkt in das Original schreiben. | Zwei Renames lassen den Zielnamen zwischenzeitlich fehlen. Eine konkurrierende Neuanlage kann die zweite Operation blockieren. In-place-Schreiben erhält die ID, bietet aber keine atomare Sichtbarkeit alter oder neuer vollständiger Bytes. | Zusätzliche sichtbare Zwischenzustände, neue Journalübergänge und neue Absturzfälle. Eine Wiederherstellung ist kein Ersatz für den geforderten atomaren Austausch. | Auf NTFS prinzipiell umsetzbare Einzeloperationen. Auf SMB zusätzliche Server- und Durability-Fragen. Semantikänderung, deshalb verworfen. |
| Durchgesetzt exklusiver Ziel-Namespace, von einer separaten Windows-Identität verwaltet. | Eine echte Berechtigungsgrenze kann fremde Mutation am Namen verhindern, während der autorisierte Prozess den Stage-Rename ausführt. Gilt nur mit nachgewiesenen Rechten und ohne bereits erteilte fremde Schreib-/Löschhandles. Ein anderes Prozessobjekt unter derselben Benutzeridentität genügt nicht. | Die unabhängige Sicherung und das bestehende Journalprotokoll können beibehalten werden. Auch Recovery muss dieselbe Besitz-, Rechte- und Namespace-Grenze erzwingen. | Plausibel für neu bereitgestellte lokale NTFS-Ziele auf unterstützten Windows-Versionen. Bestehende frei beschreibbare Benutzerverzeichnisse erfüllen den Vertrag nicht. SMB würde eine eigene serverseitige Grenze erfordern. Mittlerer bis hoher Architekturaufwand. Nicht implementiert oder nativ validiert. |
| Dateisystemseitiger Compare-and-Replace oder vollständig vermittelnder Kernel-Backend. | Theoretisch geeignet, wenn Vergleich von Ziel-ID und Namenswechsel dieselbe serialisierte Dateisystemoperation sind. Ein Filter, der zuerst separat prüft und dann lediglich denselben Rename durchreicht, erfüllt den Vertrag nicht. Für die bereits verwendeten Benutzer-APIs liegt kein solcher Vertrag vor. | Benötigt definierte Rückgabestände, persistierte Intent- und Abschlussgrenzen und Fehlernachweis nach Absturz. | Sehr hoher Aufwand, erfordert unterstützte Kernel-/Dateisystemmechanismen und gegebenenfalls Deployment eines Treibers. Keine Übertragbarkeit auf SMB angenommen. Außerhalb dieses Arbeitspakets. |

Primärquellen zur Semantik.

- [Windows-Freigabemodi](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew)
- [NT-Rename-Information](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information)
- [Win32 Rename-Information](https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-file_rename_info)
- [ReplaceFileW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-replacefilew)
- [MoveFileExW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw)
- [OpenFileById](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-openfilebyid)
- [LockFileEx](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-lockfileex)
- [Directory-Oplocks und Acknowledgement](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_request_oplock)
- [Oplocks und Oplock-Schlüssel](https://learn.microsoft.com/en-us/windows-hardware/drivers/ifs/oplock-overview)
- [TxF-Isolation und Sperren](https://learn.microsoft.com/en-us/windows/win32/fileio/txf-basic-concepts)
- [Microsoft-Empfehlung zu TxF](https://learn.microsoft.com/en-us/windows/win32/fileio/deprecation-of-txf)
- [MoveFileTransactedW und SMB](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefiletransactedw)
- [Datei- und Elternverzeichnisrechte für Delete und Rename](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-deletefilew)
- [Filter Manager](https://learn.microsoft.com/en-us/windows-hardware/drivers/ifs/filter-manager-concepts)

## Entscheidung und konkrete Architekturänderung

Für das bestehende Desktop-Modell bleibt der Windows-Produktionspfad
unverändert. Kein geprüfter Kandidat verbindet den erfolgreichen
atomaren Austausch mit der geforderten, nachgewiesenen Bindung des
Zielnamens. Der vorhandene Refusal-Test bleibt ein Schutztest. Seine
Erwartung wird nicht in einen vermeintlichen Erfolg geändert.

Der kleinste plausibel prüfbare Architekturwechsel ist ein **opt-in
verwaltetes Ziel auf lokalem NTFS**. Der ausführende Dienst oder Broker
verwendet eine eigene Sicherheitsidentität. Nur diese Identität verfügt
über die Mutationsrechte am verwalteten Zielbaum. Die CLI beantragt eine
Operation über eine authentisierte Schnittstelle. Der Broker prüft die
Genehmigung selbst und gibt keine mutierenden Handles an Clients aus.

Voraussetzungen für einen späteren Entwurf:

1. Den Baum vor der ersten Nutzung mit der getrennten Identität
   bereitstellen. Ziel, Eltern, Staging, Backup und Journal müssen vor
   fremden Mutationen geschützt sein. Die Rechteprüfung umfasst
   `DELETE` am Objekt, `FILE_DELETE_CHILD` und Erstellungsrechte am
   Elternverzeichnis sowie Rechte zum Ändern der Berechtigungen.
   Nachträgliches Ändern der DACL eines bereits beschreibbaren Ordners
   entzieht vorher geöffneten Handles ihre Rechte nicht.
2. Pro Ziel nur einen autorisierten Mutator zulassen. Der Broker bindet
   Volume, Elternkette, Zielname, Ziel-ID und Inhaltsnachweis an die
   Genehmigung. Er hält die Schutzgrenze von der letzten Prüfung bis
   zum Austausch. Stage und Ziel bleiben auf demselben geprüften
   NTFS-Volume. Dateityp-, Reparse-, Hardlink- und Stream-Prüfungen
   bleiben erhalten.
3. Das unabhängige Backup mit geprüften Bytes vor dem Austausch
   flushen und das bestehende Installations-Intent dauerhaft
   festhalten. Nach dem Austausch das installierte Objekt und das
   Backup prüfen, bevor der Abschluss oder ein Snapshot publiziert
   wird. Nach einem Broker-Abbruch muss Recovery dieselbe Schutzgrenze
   durchsetzen und den Zustand anhand von Journal, IDs und Inhalt
   ermitteln. Bei unklarer Zuordnung bleiben die Artefakte erhalten.

Dieser Wechsel ist für beliebige Benutzerordner oder SMB keine
transparente Lösung. Müssen andere Prozesse unter derselben
Benutzeridentität weiterhin direkt in das Zielverzeichnis schreiben
können, bleibt für den geforderten Vertrag eine unterstützte
dateisystemseitige, identitätsbedingte Operation erforderlich. Es
wurde weder ein Broker noch neue Infrastruktur eingerichtet.

## Native Freigabematrix für einen späteren Kandidaten

- Den erfolgreichen Austausch und die neue Stage-ID nachweisen,
  die alten Backup-Bytes prüfen und Abschlussereignisse und
  Snapshot-Generation separat verifizieren.
- Einen unabhängigen Prozess an einem deterministischen
  Synchronisationspunkt zwischen letzter Zielprüfung und Austausch
  einsetzen. Vorher gehaltene Schreib-/Löschhandles, Schreiben,
  Löschen, gewöhnlichen und POSIX-Rename, gleichinhaltige fremde
  Zielobjekte sowie den Austausch des Elternverzeichnisses prüfen.
  Ein Fremdobjekt darf auch bei später erkanntem Fehler nie
  überschrieben worden sein.
- Prozessabbruch vor und nach dem atomaren Austausch, verweigerte
  Veröffentlichung sowie fehlende oder manipulierte Sicherung prüfen.
  Recovery darf einen installierten Zustand nur bestätigen, wenn die
  protokollierten Identitäten und Inhalte stimmen. Ein Wiederanlauf
  darf die Schutzgrenze nicht umgehen.
- Vollständige MSVC-x64-Builds und CTest-Läufe auf lokalem NTFS in
  Debug und Release ausführen. Pro Konfiguration zusätzlich
  `execution_journal_tests` und `sync_cli_tests` gezielt laufen lassen.
  Die vorhandenen NTFS-Share-, Refusal- und Recovery-Prüfungen müssen
  ihre jeweiligen Sicherheitsinvarianten weiterhin prüfen.
