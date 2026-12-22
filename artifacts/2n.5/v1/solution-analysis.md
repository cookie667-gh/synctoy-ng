# 2n.5 v1 | Technische Bewertung

## Schutzbedingung und Ist-Zustand

Die zu schützende Zuordnung ist **Volume, Elternverzeichnis-ID, Zielname
→ genehmigte Datei-ID**. Sie muss unmittelbar bis zum wirksamen
Austausch gelten. Ein offener Handle hält das Objekt erreichbar. Seine
Existenz allein bindet dessen Namen nicht. Ein Fremdobjekt mit
identischem Inhalt bleibt anhand seiner Datei-ID zu unterscheiden.
Nachträgliches Messen kann eine bereits erfolgte falsche Namensmutation
aufdecken, aber den Eingriff nicht verhindern.

Im lokalen Stand ruft `ExecutionJournalSession::replace_file()`
(`src/snapshot_store.cpp:3249`) `ExecutionStaging::install()`
(Zeile 3204) auf. Dieser Pfad erstellt und prüft Stage und unabhängige
Sicherung und schreibt die Installationsabsicht dauerhaft. Anschließend
prüft `perform_installation()` (Zeile 2650) Ziel, Stage, Backup und
Elternkette erneut. Auf Windows halten die Verzeichnis-Guards
`FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES` mit
`FILE_SHARE_READ | FILE_SHARE_WRITE`. Das schützt die geöffneten
Verzeichnisse vor konkurrierenden DELETE-Öffnungen. Es sperrt nicht
automatisch deren Kindnamen.

Der zusätzlich geöffnete Ziel-Guard hält `GENERIC_READ` und
`FILE_SHARE_READ`. Der reguläre Stage-Handle hält
`GENERIC_READ | GENERIC_WRITE | DELETE` mit `FILE_SHARE_READ`.
`windows_rename()` (Zeile 964) übergibt den Stage-Handle,
Eltern-Handle und Zielnamen an `NtSetInformationFile`,
`FileRenameInformationEx`, mit `REPLACE_IF_EXISTS | POSIX_SEMANTICS`.
Der Kernelaufruf hat kein Feld für die erwartete Ziel-ID. Die
exklusive Neuanlage verwendet dagegen Rename ohne Replace-Flag und
scheitert bei belegtem Namen. Das ist eine atomare Prüfung auf
Abwesenheit. Sie lässt sich nicht auf Ersetzung bei erwarteter
Objektidentität übertragen.

A/B/C belegen die Grenzen genau dieser Share-Mode-Kombinationen. Sie
prüfen weder Oplock-ACK noch TxF. Der gerichtete Regressionstest prüft
den nativen Status, Sicherung und Recovery. Die Testassertion im
Produktionspfad (`tests/execution_journal_tests.cpp:1743`) wertet
`std::system_error` als Referenz aus und prüft Code und
Operationspräfix separat. Das dokumentierte Scheitern nach dem
Rename-Versuch führt zum Journalzustand `uncertain`. Der Code
veröffentlicht dabei keinen Snapshot.
[2n.2](../../2n.2/v1/summary.md) · [2n.3](../../2n.3/v1/summary.md) ·
[2n.4](../../2n.4/v1/solution-analysis.md) ·
[FILE_RENAME_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information)

## Datei- und Verzeichnis-Oplocks

Microsoft unterscheidet den **Break**, eine eventuell erforderliche
**Bestätigung** und die Frage, ob der auslösende I/O **darauf wartet**.
Diese drei Eigenschaften sind je nach Operation verschieden. Die
veröffentlichten Tabellen behandeln unter anderem
`FileRenameInformation`, `FileLinkInformation` und
`FileDispositionInformation`. Für die bestehende Kombination
`FileRenameInformationEx` mit POSIX-Ersetzung eines bereits
vorhandenen Ziels liefern sie keinen vollständigen Nachweis. Gerade
dieser Zielpfad und die Ex-Disposition gehören in die native Messung.

| Oplock | Relevante dokumentierte Semantik |
| --- | --- |
| Level 1, Level 2, Read (R), Read-Write (RW) | Der dokumentierte Rename-/Link-Pfad bricht diese Typen nicht und wartet dort nicht auf ACK. Ihre Reaktion auf Schreib- oder Open-I/O ändert diese Rename-Eigenschaft nicht. |
| Batch und Filter | Bei betroffenem Stream und abweichendem Oplock-Key kann der dokumentierte Rename-/Link-Pfad bis zum ACK warten. Eine Bestätigung mit angekündigtem Schließen kann wartende I/O bis zum Handle-Schließen verzögern. Das gewährt dem Stage-Handle keine Auswahlberechtigung für den Zielnamen. |
| Read-Handle (RH) | Dokumentierter Rename/Link kann von RH auf R brechen und auf ACK warten. Bei einem Open aus anderem Grund als einem Share-Konflikt kann der Open trotz erforderlichem ACK sofort fortfahren. Dokumentierte Größenänderungen können ebenfalls vor ACK fortfahren. |
| Read-Write-Handle (RWH) | Dokumentierter Rename/Link kann von RWH auf RW brechen und auf ACK warten. Für Open und Größenänderungen gelten eigene ACK-Regeln. Die Zulässigkeit der Gewährung mit vorhandenen Handles muss separat protokolliert werden. |
| Verzeichnis-R/RH | Breaks bei einer Änderung des Verzeichnisinhalts dienen der Cache-Invalidierung. Das ACK hält den Vorgang dabei nicht auf. Bei einem Rename oder Delete des Verzeichnisses selbst gibt es für RH andere ACK-Regeln. Ein zusätzlicher Datei-Oplock macht aus der Benachrichtigung für Verzeichnisinhalte keinen exklusiven Kindnamenschutz. |

Ein Oplock-Key gehört zum `FILE_OBJECT` und die Vergleiche betreffen
den betreffenden Stream. Ein duplizierter Handle bleibt beim selben
Dateiobjekt. Eine gewöhnliche separate Öffnung erhält einen eigenen
Key. Gleiche Prozess-ID bietet keinen Freipass. Der Break-Output
meldet Oplock-Stufe und Flags sowie gegebenenfalls AccessMode/ShareMode,
keine verlässliche Prozess- oder Operationsidentität, anhand derer
unser Rename freigegeben und ein fremder Rename zurückgehalten werden
könnte. Der vorhandene Stage-Handle bezeichnet einen anderen Stream.
Auch `FILE_OPEN_REQUIRING_OPLOCK` schließt ein Fenster zwischen Open
und Oplock-Anforderung. Es fügt dem späteren Rename keine erwartete
Ziel-ID hinzu.

Die engste offene Oplock-Hypothese ist, dass NTFS für den eigenen
Rename vom Stage-Stream eine nutzbare Ausnahme bietet, während
derselbe Ziel-Oplock alle fremden Operationen blockiert. Sie erfordert
eine Messung mit zurückgehaltenem ACK, eigenem Rename und einem
fremden Rename mit denselben Flags und effektiven Rechten. Falls
beide hängen oder beide fortfahren, erfüllt diese Variante die
Anforderung nicht. Nach einem Break und ACK darf ein Recheck keinen
neuen Replace-Versuch ohne wiederhergestellte Namensbindung auslösen.
Handle-Schließen bestätigt einen Break implizit. Für Absturz und
Recovery bleiben daher die Journalabsicht und die tatsächlichen
Objektidentitäten maßgeblich. Eine SMB-Lease bietet keine hier
übertragbare Zusage.
[Oplock overview](https://learn.microsoft.com/en-us/windows-hardware/drivers/ifs/oplock-overview) ·
[Open-Regeln](https://learn.microsoft.com/en-us/windows-hardware/drivers/ifs/irp-mj-create2) ·
[Set-Information-Regeln](https://learn.microsoft.com/en-us/windows-hardware/drivers/ifs/irp-mj-set-information2) ·
[ACK-Regeln](https://learn.microsoft.com/en-us/windows-hardware/drivers/ifs/acknowledging-oplock-breaks) ·
[FSCTL_REQUEST_OPLOCK](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_request_oplock)

## TxF und weitere Alternativen

**TxF ist der wichtigste noch offene native Versuch.** Ein lesender
Transaktionshandle genügt nicht. Microsoft dokumentiert Read-Committed
und folglich mögliche unterschiedliche Ergebnisse bei wiederholtem
Öffnen. Ein über `CreateFileTransactedW` für Änderung geöffnetes
Dateiobjekt erwirbt dagegen eine transaktionale Schreibsperre. Externe
Mutationen des transaktional gesperrten Objekts können mit Sharing
Violation oder Transactional Conflict scheitern. Die entscheidende
Frage ist, ob der Schutz auch die Ersetzung seines **Namens durch
eine andere Quelldatei** und präexistierende Handles erfasst und ob
derselbe KTM-Kontext den eigenen Austausch mit gehaltenem Zielhandle
zulässt.

Dafür den Zielnamen in der Transaktion als Schreiber öffnen. Typ,
Reparse-Status, Volume und erwartete Datei-ID erst unter dieser Sperre
prüfen. Die Transaktion muss den Stage-Rename selbst umfassen.
`MoveFileTransactedW` ist ein erster Pfad. Als unabhängiger zweiter
Pfad ist `SetFileInformationByHandle(FileRenameInfo)` auf einem in
derselben Transaktion geöffneten Stage-Handle dokumentiert. Dessen
Rename-Klasse ist separat vom heutigen nativen
`FileRenameInformationEx` zu testen. AN/AUS-Vergleich mit nur
lesendem TxF-Handle muss zeigen, welche Sperre tatsächlich greift.
Für verbleibende Pfadauflösung den vorhandenen Elternschutz halten
und die erwartete Eltern-ID prüfen. Der Dir-Pin, den TxF für Vorfahren
einer transaktional **modifizierten** Datei dokumentiert, darf nicht
allein für den Zeitpunkt des Öffnens unterstellt werden.

Ein positiver Versuch wäre eine Aussage für die geprüfte Windows- und
NTFS-Version. Microsoft empfiehlt Alternativen, da die API künftig
fehlen kann. Die Dokumentation zu `MoveFileTransactedW` weist SMB
3.0 als nicht unterstützt aus. Ein negativer Capability-Test bedeutet
`nicht verfügbar`, und ein Sharing-Konflikt des eigenen Renames
bedeutet `Austausch unter der Sperre fehlgeschlagen`. In beiden
Fällen bleibt der heutige Pfad gesperrt. Kein Fallback auf einen
normalen Namen-Rename.
[TxF-Isolation und Sperren](https://learn.microsoft.com/en-us/windows/win32/fileio/txf-basic-concepts) ·
[Transacted File I/O](https://learn.microsoft.com/en-us/windows/win32/fileio/programming-considerations-for-transacted-fileio-) ·
[MoveFileTransactedW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefiletransactedw) ·
[Microsofts TxF-Empfehlung](https://learn.microsoft.com/en-us/windows/win32/fileio/deprecation-of-txf)

| Alternative | Bindung und verbleibende Grenze | Folge für SyncToy NG |
| --- | --- | --- |
| `ReOpenFile`, Share-Modi, festgehaltener Eltern-Handle | Share-Checks gelten für konkurrierende Opens am Objekt. Pfadrelativität schützt die Elternauflösung. Mit DELETE-Freigabe bleibt der Kindname veränderbar. A/B/C zeigen die beobachtete Grenze beider sinnvollen Guard-Varianten. | Keine sichere Änderung am bestehenden Guard. |
| `OpenFileById`, Handle-Disposition, zwei Renames | Datei-ID-Open und Disposition adressieren ein Objekt. Sie verknüpfen die Mutation nicht atomar mit der Installation einer anderen Datei am Namen. Zwei getrennte Mutationen können die Zuordnung vorübergehend auflösen. | Ablehnen. Backup und Journal könnten die entstandene Lücke nur nachträglich erfassen. |
| `MoveFileExW`, `ReplaceFileW`, POSIX-Rename, Rename mit Root-Handle | Der Zieloperand ist ein Name. `ReplaceFileW` bietet Backup-Integration und dokumentierte partielle Fehlerzustände, aber keine erwartete Ziel-ID. | Keine neue Sicherheitsgarantie. Windows- oder SMB-Verfügbarkeit einzelner APIs ändert das nicht. |
| `LockFileEx`, Mutex, WAL, Datenbanktransaktion | Byte-Range-Sperren reservieren keinen Namensraumeintrag. Mutex und WAL wirken nur für kooperierende Schreiber. Eine Datenbank kann ihre eigenen Datensätze bedingt aktualisieren, ein normaler Dateisystemschreiber nimmt jedoch nicht an dieser Transaktion teil. | Weiterhin für eigene Koordination und Recovery brauchbar. |
| Eigener Minifilter oder exklusiv verwalteter Namensraum | Ein Filter müsste alle relevanten Namens- und Mutationsoperationen vermitteln. Ein verwalteter Zielbaum braucht eine durch OS-Rechte erzwungene Trennung und den Ausschluss bereits offener Mutationshandles. Ein zweiter Prozess mit gleichem Token schafft diese Trennung nicht. | Andere Architektur mit eigener Prüfung. Treiber, Dienst und getrennte Identität liegen außerhalb dieser Untersuchung. |

Die untersuchten dokumentierten Win32- und NT-Operationen stellen
kein Compare-and-Replace mit erwarteter Ziel-Datei-ID bereit. Daraus
folgt kein allgemeiner Unmöglichkeitsbeweis für jede NTFS-Version.
Eine Lösung für normale Benutzerverzeichnisse braucht entweder eine
vom Dateisystem tatsächlich erzwungene Namensbindung oder einen
Mechanismus, der sämtliche konkurrierenden Namensmutationen bis zum
Commit ausschließt.
[OpenFileById](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-openfilebyid) ·
[ReplaceFileW](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-replacefilew) ·
[LockFileEx](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-lockfileex)

## Variante E | Zwei exklusive Renames

**Bewertung:** E kann mit separaten No-Replace-Operationen die engere
Eigenschaft „keine fremde Zieldatei überschreiben“ erreichen. Der
Austausch unter dem ursprünglichen Namen wird dadurch nicht atomar.
Zwischen zwei erfolgreichen Renames können andere Prozesse Abwesenheit
beobachten oder den Namen neu belegen. Ein einziges Gegenbeispiel
genügt: A verschiebt das Original nach `.synctoy-old-…`, B liest
`FILE_NOT_FOUND` oder erzeugt eine Datei, A kann dann höchstens
kollisionsfrei abbrechen. Auch ein späterer erfolgreicher Rollback
würde die beobachtete Lücke nicht rückgängig machen.

Die stärkste Versuchsanordnung verwendet für das Herausnehmen den
**geprüften Original-Handle selbst**. Er müsste `GENERIC_READ | DELETE`
bei `FILE_SHARE_READ` tragen, damit eigene Umbenennung über diesen
Handle möglich ist und neue fremde Schreib- und DELETE-Öffnungen
scheitern. Die vorhandenen Handles müssen den zusätzlichen DELETE-Zugriff
zulassen. Andernfalls scheitert der Guard-Erwerb sicher. Die heutige
Variante mit einem separaten `GENERIC_READ`-Guard kann dafür nicht
einfach beibehalten werden. Seine fehlende DELETE-Freigabe blockiert
das Öffnen eines zusätzlichen Handles mit DELETE.

Vor dem ersten Rename müssen der sichtbare Quellname, der
DELETE-Handle und die freigegebene Original-ID übereinstimmen.
Schutz der Eltern-Handles, Reparse-Prüfung, Ein-Link-Prüfung sowie
Sicherung und Inhaltsprüfung bleiben erforderlich. Schritt 5 darf
nicht bloß einen erneut aufgelösten Quellpfad umbenennen. Ein
nachgelagerter ID-Check würde dann zwar einen Konflikt erkennen,
könnte die fremde Datei aber bereits aus ihrem Namen entfernt haben.
Die Exklusivität des belegten Zielnamens bis zum ersten Rename und
die Verträglichkeit der gehaltenen Handles sind nativ zu prüfen.

Beide Renames verwenden dasselbe geprüfte Eltern-Handle und
**No-Replace**. Ein vorhandener `.synctoy-old-…`-Name stoppt die
erste Mutation. Nach dem ersten Rename müssen Original-Handle und
Old-Name noch zur genehmigten Original-ID gehören und der Inhalt
muss stimmen. Eine nach Schritt 5 am Ziel angelegte Datei stoppt die
Installation auch bei identischem Inhalt. Dabei bleiben fremdes
Ziel, unabhängiges Backup und Original unter Old erhalten. Das
Backup ist eine eigene Datei. Es darf nicht mit dem per Rename
verschobenen Original gleichgesetzt werden.

**Recovery-Entwurf:** Vor dem ersten Rename Original- und Eltern-ID,
Stage- und Backup-ID, Old-Name und Absicht dauerhaft protokollieren.
Den geprüften Zustand „Original unter Old“ dauerhaft erfassen, bevor
die nächste Absicht für die Installation geschrieben wird. Bei
Abbruch beide Namen, den unabhängig gesicherten Inhalt und alle IDs
prüfen. Typische eindeutig beobachtbare Zustände sind Original am
Ziel, Original unter Old bei fehlendem Ziel und Original unter Old
bei belegtem Ziel, das nachweislich unsere Stage-ID trägt. Fehlt
Identitätsevidenz oder trägt das Ziel eine fremde ID, Lauf blockieren.
Weder Installation noch Rückbenennung dürfen ein vorhandenes Ziel
überschreiben. Keine automatische Rückbenennung oder Bereinigung.
Jeder mögliche Wiederherstellungseingriff braucht eine eigene
dauerhafte Absicht. Snapshot erst nach vollständiger Nachprüfung.
Eine native Sequenz mit zwei Renames **innerhalb** von TxF wäre ein
gesonderter Versuch. Dabei müsste die Isolation den Zwischenzustand
vollständig vor Fremdprozessen verbergen und die geprüfte Namensbindung
bis zum Commit schützen.

E bleibt daher als Diagnose und möglicher Entwurf für einen gesondert
freigegebenen Ablauf mit sichtbarer Unterbrechung geeignet. Für 2n.5
bleibt das Atomaritätskriterium unverändert. SMB wird daraus nicht
freigegeben.
[FILE_RENAME_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information)

## Backup, Journal und Recovery

Auch ein erfolgreicher TxF-Versuch würde die Journalgrenzen nicht
entfernen. Vor Mutation müssen Backup, Stage, genehmigte Identitäten
und Absicht schon dauerhaft im jetzigen Journal nachvollziehbar sein.
Das Backup bleibt unabhängig vom möglichen Rollback. Ein
Dateisystem-Commit und die spätere dauerhafte Statusänderung des
Journals bzw. von `CURRENT` sind unterschiedliche Ereignisse.
Nach einem Prozessabbruch oder unklaren Commit-Ausgang darf Recovery
anhand von Ziel-, Stage- und Backup-ID prüfen. Gleiche Bytes einer
anderen Datei genügen dabei nicht. Keine automatische Wiederholung,
kein Löschen von Stage oder Backup und keine Snapshot-Veröffentlichung
bei unklarer Zuordnung. SMB-Schreibzugriffe bleiben ausgeschlossen.
