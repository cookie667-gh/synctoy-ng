# Ursache und Korrektur

## Fehlerstelle

`ExecutionJournalSession::Impl::protect_conflict_directory()` hielt die mit `open_store_chain(..., deny_rename)` geöffneten Verzeichnisse fest. Im Pfad unterhalb des Volume-Ankers öffnete `NtCreateFile` die Komponenten mit `FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES` sowie dem vom Helfer angeforderten `SYNCHRONIZE`. Der Share-Modus war `FILE_SHARE_READ | FILE_SHARE_WRITE`. Im Original wurde das Koordinator-Handle mit `ReOpenFile` und dem zusätzlichen Recht `READ_CONTROL` erneut geöffnet. Schlägt das fehl, wird die gemeldete Ausnahme vor der Besitzer- und ACL-Auswertung ausgelöst.

Microsoft beschreibt für `ReOpenFile` einen über `CreateFile` erzeugten Eingabe-Handle. Der vorhandene Handle erfüllt diese dokumentierte Voraussetzung nicht. Die Share-Masken boten statisch keinen Hinweis auf einen gegenseitigen Ausschluss zwischen den beiden Öffnungen. Die vorhandenen Handles teilen Lesezugriffe, während beide den Delete-Share verweigern und selber keinen `DELETE`-Zugriff verlangen. Fehlende Zugriffsrechte aus der tatsächlichen Windows-DACL bleiben als weitere Ursache möglich. [ReOpenFile](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-reopenfile) · [CreateFileW](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew)

## Neue Öffnung

- Die Anwendung hält die bereits geprüfte Verzeichniskette und deren Schutz vor konkurrierenden Delete-Öffnungen während der Operation.
- Der erneute Zugriff öffnet ausschließlich den Koordinatornamen relativ zum geprüften Eltern-Handle über `open_windows_relative()` und `NtCreateFile`. Das Blatt verlangt `READ_CONTROL | FILE_READ_ATTRIBUTES` plus `SYNCHRONIZE` und nutzt `FILE_DIRECTORY_FILE` sowie die vorhandenen Reparse-Schutzoptionen. Der Share-Modus bleibt Lesen und Schreiben ohne Delete-Share.
- Das resultierende Objekt muss ein Verzeichnis ohne Reparse Point sein und dieselbe Volume- und Objektidentität wie der ursprüngliche Koordinator haben. Ein Volume-Anker ohne Eltern-Handle wird als Konfliktspeicher abgewiesen.
- `GetSecurityInfo` liest Besitzer und DACL über den neuen Handle. Die bisherigen Prüfungen für den wirksamen Benutzer, SYSTEM, Administratoren und Creator Owner Rights gelten weiter. Unzulässige Mutation, unbekannte wirksame ACE-Typen und fehlende Sicherheitsevidenz führen zum Abbruch. Die Produktionslogik ändert keine Berechtigungen.
- Andere `ReOpenFile`-Aufrufstellen liegen außerhalb dieser Korrektur. Der lokale NTFS-Schutz und der UNC-/SMB-Schreibschutz bleiben bestehen.

[Microsoft zu NtCreateFile](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntcreatefile) · [Microsoft zu GetSecurityInfo und READ_CONTROL](https://learn.microsoft.com/en-us/windows/win32/api/aclapi/nf-aclapi-getsecurityinfo)

## Lokale Änderungen

| Datei | Umfang |
| --- | --- |
| `src/snapshot_store.cpp` | Handle-relativer Sicherheitszugriff und Wiederverwendung des bestehenden Richtliniencodes |
| `src/snapshot_store_test_access.h` | Interner Testzugang für Besitzerprüfung und deterministischen Identitätswechsel |
| `tests/execution_journal_tests.cpp` | Isolierte Sicherheitsregression, auch über `--ntfs-coordinator-security` aufrufbar |

Die Sicherheitsregression startet mit einem geschützten Koordinator. Weitere NTFS-Fixtures geben einem fremden Principal jeweils das Recht zum Anlegen von Dateien oder zum Löschen von Kindern, beziehungsweise setzen eine bedingte Allow-ACE. Die Besitzerprüfung verwendet einen Windows-Sicherheitsdeskriptor mit abweichenden SIDs. So benötigt sie keine Berechtigung zum Zuweisen eines fremden Besitzers auf dem Volume. Der Austauschtest hält das ursprüngliche Objekt offen, benennt es um und erzeugt ein anderes an derselben Stelle. Er erwartet die konkrete Identitätsdiagnose.
