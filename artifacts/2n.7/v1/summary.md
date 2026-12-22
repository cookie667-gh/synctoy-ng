# 2n.7 | TxF-Kontrolltest für das offene Zielhandle

**Status:** Der eigenständige A/B/C-Test ist implementiert und statisch
geprüft. Native MSVC-x64-Builds und NTFS-Läufe in Debug und Release
stehen aus. Ob das offene Zielhandle Win32 5 verursacht, bleibt
daher offen.
[Prüfprotokoll](test-results.md)

Im gemeldeten 2n.6-Lauf war das Ziel mit
`GENERIC_READ | GENERIC_WRITE` und allen drei Share-Flags
transaktional geöffnet. Das Programm hielt das Handle über den
Rename und die Finalisierung hinweg. Die Stage war vor der
Transaktion angelegt und geschlossen. Der Fremd-Rename scheiterte
mit `STATUS_TRANSACTIONAL_CONFLICT`, der eigene
`MoveFileTransactedW` mit Win32 5. Der Rollback wurde als erfolgreich
gemeldet. Die NTFS-Regeln zum klassischen Replace eines offenen
Ziels machen das Handle zum führenden Verdacht. Die bisherige
Fehlermeldung isoliert die Ursache nicht.
[2n.6-Testcode](https://github.com/cookie667-gh/synctoy-ng/blob/eeda22b7b7c32c2a7ef1945d6185a502d29bc092/artifacts/2n.6/v1/ntfs_lock_probe.cpp#L740) ·
[Fehleranalyse](../../2n.6/v1/txf-failure-analysis.md)

## Kontrollaufbau

| Variante | Unmittelbar beim Rename |
| --- | --- |
| A | Die vorab mit einem normalen Lesehandle gemessene Ziel-ID ist bekannt. Dieses Handle ist geschlossen. Kein transaktionaler Ziel-Open. |
| B | Identischer transaktionaler Ziel-Open wie bei C. ID und Bytes wurden auf diesem Handle geprüft. Das Handle wird vor dem Rename geschlossen. Die Transaktion bleibt aktiv. |
| C | Der geprüfte transaktionale Zielhandle bleibt beim Rename und bis nach Commit bzw. Rollback offen. |

Alle Varianten verwenden getrennte, gleich angelegte Fixtures im
selben lokalen NTFS-Ordner. Die Dateien heißen jeweils `stage` und
`target` und enthalten identische Testdaten je Rolle. Sie müssen
verschiedene Objekt-IDs haben. Alle Messhandles des Baseline-Scans
sind vor Transaktionsbeginn geschlossen. B und C verwenden dieselben
Zugriffsrechte, Share-Flags und Open-Flags wie der 2n.6-Schreibtest.
Alle Varianten nutzen dieselbe Transaktionskonfiguration,
`MoveFileTransactedW(..., MOVEFILE_REPLACE_EXISTING, tx)` und
denselben Verzeichnis-Handle-Schutz. Es gibt keinen Fremdprozess
und keinen Ersatzpfad.

Der Test erfasst den Rückgabewert und bei Fehlern unmittelbar den
Win32-Code. Die Rename-API legt den zugrunde liegenden NTSTATUS
nicht offen. Der Trace gibt deshalb keinen aus Win32 5
zurückgerechneten NTSTATUS aus. Vor Versuchsstart und nach
Finalisierung protokolliert der Test Volume-ID, Datei-ID und
die kleinen Fixture-Bytes für beide Namen. Eine erfolgreiche
Ersetzung setzt erfolgreichen Commit, einen fehlenden Stage-Namen
und die ursprüngliche Stage-ID samt Stage-Bytes am Ziel voraus.
Ein verifizierter Rollback nach Rename-Fehler setzt unveränderte
Fixture-IDs und Inhalte beider Namen voraus. Die Fixtures bleiben
in allen Fällen erhalten.

## Auswertung

| Natives Muster | Schlussfolgerung |
| --- | --- |
| A und B verifiziert erfolgreich, C beim Rename Win32 5 und Rollback verifiziert | Das weiterhin offene Zielhandle ist unter diesen Bedingungen als unterscheidender Faktor ausreichend eingegrenzt. Welche interne NTFS-Operation genau verweigert wurde, bleibt ohne Trace offen. |
| A erfolgreich, B und C verweigert | Bereits der transaktionale Ziel-Open bzw. sein verbleibender Transaktionszustand kommt als Faktor infrage. Das Offenhalten allein erklärt das Muster nicht. |
| A verweigert | Der Fehler tritt ohne Zielhandle auf. Gemeinsame Ursachen wie Rechte, Verzeichnisschutz, TxF-Verfügbarkeit oder Replace eines vorhandenen Ziels isolieren. |
| C erfolgreich oder Muster wechselt | Der historische Fehler wurde durch den isolierten Test nicht stabil reproduziert. Das Umfeld des 2n.6-Laufs kann relevant sein. |
| Setup, Commit/Rollback oder Endprüfung fehlen bzw. schlagen fehl | Der Fall ist nicht auswertbar. Rohlogs und Fixtures erhalten. |

Der Test gibt keine Aussage darüber ab, ob nach Schließen des
Zielhandles ein anderer Prozess den Zielnamen neu belegen kann.
Damit liefert auch ein vollständig erfolgreicher Lauf keinen
Nachweis für Race-Sicherheit.

## Ausführung

Die lokale Implementierung liegt im selben Verzeichnis in
`txf_target_handle_probe.cpp`, `CMakeLists.txt` und
`run-native.ps1`. Der Bericht ist separat veröffentlicht.
Für den Build müssen die drei freigegebenen lokalen
Diagnosedateien vorhanden sein.

Aus einer nicht erhöhten Developer PowerShell auf einem
Windows-x64-Rechner mit lokalem NTFS:

```powershell
.\artifacts\2n.7\v1\run-native.ps1
```

Der Treiber legt unter `%LOCALAPPDATA%/synctoy-ng-builds` ein
eigenes Ausgabeverzeichnis an. Er baut Debug und Release mit dem
nativen VS-Generator und führt je Konfiguration die Reihenfolgen
ABC, BCA und CAB aus. Für eine andere installierte Visual-Studio-
Version kann `-Generator` gesetzt werden. Der Treiber schreibt
Konfiguration, Build, Ausgabe, Fehler und Exitcodes getrennt
und protokolliert einen Watchdog-Abbruch. Ein Programm-Exitcode 0
bedeutet, dass alle drei Ergebnisse eindeutig beobachtbar waren.
Er kann erwartete, durch verifizierten Rollback abgeschlossene
Rename-Fehler enthalten.
