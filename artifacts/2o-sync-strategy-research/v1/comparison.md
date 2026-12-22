# 2o | Quellenvergleich

Die Belege sind mit **Q** (Quellcode), **D** (Dokumentation) und **T**
(eigene Untersuchung) gekennzeichnet. Die Quellcodedateien wurden
lesend abgerufen. Referenzstände sind FreeFileSync
`c3d038d6c56e510076a8d6a33739612b7b7c7b21` im vom Auftrag genannten
Mirror sowie rsync `aeec62c85e8246abf515db3af94ffa91237b245b` aus
Upstream. Aussagen zur Implementierung beziehen sich auf diese
Stände und die jeweils genannten Backends.

## FreeFileSync

- **Q · Basis und Änderungen.** `loadLastSynchronousState()` liest
  je einen Datenbankcontainer aus beiden Basisordnern und kombiniert
  die Streams einer gemeinsamen Session-ID. Einträge halten
  unter anderem Vergleichsart, Größe, Änderungszeiten und
  Fingerprints je Seite. `compareDbEntry()` verwendet den
  Fingerprint bei regulären Dateien bewusst nicht zur Klassifikation
  einer Inhaltsänderung gegenüber der Basis. Hier zählen Größe und
  Zeitvergleich. Ein fehlender Eintrag bei bekannter Basis kann
  eine Löschung darstellen, ein zuvor unbekannter vorhandener
  Eintrag eine Neuanlage. Verschiedene aktuelle Vergleichsvarianten
  (Zeit/Größe, Inhalt oder Größe) bestimmen den Vergleich zwischen
  den Seiten. Ohne verwendbare gemeinsame Basis warnt der
  richtungsbasierte Pfad und fällt auf Vergleichsregeln zurück.
  `saveLastSynchronousState()` vergibt für ein Update eine gemeinsame
  neue Session-ID. Sie reduziert das Risiko, Teilstände zu
  vermischen. Die beiden Datenbankdateien werden dadurch nicht
  in einer einzigen atomaren Operation veröffentlicht.
  `synchronization.cpp` kann die aktualisierten Vergleichsdaten
  auch nach Abbruch speichern. Das ist keine transaktionale
  Wiederaufnahme mit Dateioperationsjournal.
  [Datenbank lesen](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/db_file.cpp#L837) ·
  [Datenbank schreiben](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/db_file.cpp#L920) ·
  [Basisvergleich](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/algorithm.cpp#L228) ·
  [Abbruchpfad](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/synchronization.cpp#L2899)
- **Q · Konflikte und Moves.** `setSyncDirForChange()` meldet
  Änderungen beider Seiten als Konflikt, wenn deren konfigurierte
  Synchronisationsrichtungen auseinanderlaufen. Gleichgerichtete
  Regeln können die Operation zulassen. Probleme beim Scan oder
  Vergleich (z. B. uneindeutige Namen und Lesefehler) können im
  Modell ebenfalls Konflikte ergeben. `DetectMovedFiles` korreliert
  unter anderem über Pfad und eindeutige bekannte Fingerprints,
  verwirft doppelte IDs für die Zuordnung und prüft Metadaten.
  Move-Erkennung ist eine Zuordnung von Planungsereignissen. Sie
  garantiert keine unveränderte Zielbindung während eines späteren I/O.
  [Moves und Eindeutigkeit](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/algorithm.cpp#L334) ·
  [Richtungsregeln](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/algorithm.cpp#L760) ·
  [Vergleich](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/comparison.cpp#L712)
- **Q · Alte Versionen.** Der Overwrite-Pfad ruft den
  Lösch-/Archivierungs-Callback auf. Je nach Konfiguration ist
  dauerhaftes Löschen, Papierkorb oder Versionierung vorgesehen.
  Versionen werden unter dem ursprünglichen relativen Pfad in einem
  Archiv abgelegt, mit einer ersetzbaren Version oder Zeitstempel im
  Ordner- bzw. Dateinamen. Das Archiv versucht zuerst einen Move.
  Bei nicht unterstütztem Move kopiert es und entfernt die Quelle
  erst nach erfolgreicher Kopie. Bestehende Archivnamen können ersetzt
  werden. Der geprüfte Kopier-Fallback fordert keine transaktionale
  Kopie des Archivobjekts an. Aufbewahrungsregeln können
  Zeitstempelversionen später entfernen. Für die Wiederherstellung
  dienen die archivierten Dateien. Das ist keine Garantie für eine
  erfolgreiche Wiederherstellung nach jedem Abbruch.
  [Overwrite- und Archivierungs-Callback](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/synchronization.cpp#L1883) ·
  [Archivierung und Aufbewahrung](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/versioning.cpp#L77)
- **Q · Austausch zur Laufzeit.** Bei aktiviertem Fail-Safe-Pfad
  ohne native Transaktionskopie erstellt `copyFileTransactional()`
  eine Nachbardatei, kopiert dorthin, ruft dann die Behandlung des
  alten Ziels auf und verschiebt anschließend die Stage. Das
  schränkt sichtbare Teilkopien ein. Zwischen Entfernung und
  Rename kann der Zielname fehlen. Im geprüften POSIX-nativen
  Backend bedeutet `replaceExisting=false` eine separate
  `lstat`-Prüfung vor gewöhnlichem `rename()`. Eine Belegung
  nach dieser Prüfung kann trotzdem überschrieben werden. Die
  optionale Inhaltsprüfung im Synchronisationspfad erfolgt nach
  der Installation.
  [Stage und Rename](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/afs/abstract.cpp#L164) ·
  [Nativer Aufruf](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/afs/native.cpp#L625) ·
  [POSIX-Rename-Wrapper](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/zen/file_access.cpp#L295) ·
  [Optionale nachgelagerte Prüfung](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/synchronization.cpp#L2271)
- **Q · Sperren und Fehler.** Der optionale Verzeichnislock für
  vorhandene native Basispfade beginnt vor dem Vergleich. Er
  verwendet exklusives Erstellen einer Lockdatei, Prozessdaten,
  Lebenszeichen und Prüfung verwaister Sperren. Er koordiniert
  Teilnehmer, die dieselbe Lock-Konvention einhalten. Er sperrt
  die Nutzdateien nicht gegen einen Editor oder andere Prozesse.
  Dateioperationen melden Fehler über den Callback-Pfad. Der
  geprüfte POSIX-Pfad gibt Fehler beim Öffnen, Kopieren oder
  Rename weiter und räumt je nach Phase die Stage auf. Der
  Parameter `copyLockedFiles` allein belegt für diesen Mirror
  keinen aktiven Windows-VSS-Pfad. Das Verhalten eines aktuellen
  FreeFileSync-Windows-Binaries mit gesperrten Dateien bleibt offen.
  [Lock vor Vergleich](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/comparison.cpp#L1154) ·
  [Lock-Erwerb und Lebenszeichen](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/dir_lock.cpp#L418) ·
  [Fehlerpfad](https://github.com/hkneptune/FreeFileSync/blob/c3d038d6c56e510076a8d6a33739612b7b7c7b21/FreeFileSync/Source/base/synchronization.cpp#L1404)

## rsync

- **D/Q · Transferentscheidung.** rsync überträgt gerichtet.
  Standard ist der Größen-/Zeitvergleich. Regeln wie `--checksum`,
  `--update`, `--ignore-existing` und `--delete` verändern die
  Auswahl. Sie führen keine gemeinsame Vorversion pro Paar und
  liefern keine Drei-Wege-Erkennung von unabhängig geänderten
  Seiten. Die Übertragungsprüfung in `receive_data()` dient der
  Integrität der rekonstruierten Übertragung. Sie ist keine
  Objektidentitätsprüfung am Zielnamen.
  [Handbuch](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/rsync.1.md#L39) ·
  [Übertragungsprüfung](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/receiver.c#L701)
- **Q/D · Stage und Abschluss.** `open_tmpfile()` erstellt die
  temporäre reguläre Datei per mkstemp-Variante üblicherweise
  im Zielverzeichnis. Nach empfangenen und geprüften Daten sowie
  erfolgreichem Schließen bereitet `finish_transfer()` Attribute
  vor und veröffentlicht per Rename. Der untersuchte Stand
  kann relative Pfade über gehaltene Verzeichnishandles
  auflösen. Das verhindert keine Neubelegung desselben
  Namens. Standardmäßig werden unvollständige Dateien entfernt.
  `--partial` und `--partial-dir` verändern das
  Aufbewahrungsverhalten. `--delay-updates` sammelt fertige
  Dateien und installiert sie in einzelnen Renames am Ende,
  ohne einen gemeinsamen Commit aller Dateien.
  [Stage](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/receiver.c#L434) ·
  [Abschluss](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/rsync.c#L935) ·
  [Teiltransfers und verzögerte Updates](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/rsync.1.md#L3998)
- **Q/D · Backups und Parallelität.** `--backup` und
  `--backup-dir` sichern alte Ziele bei Ersatz oder Löschung.
  Der Pfad kann je nach Fall verlinken, umbenennen oder kopieren.
  Wiederverwendete Namen oder Suffixe bilden keine unveränderliche
  Versionshistorie. Für mehrere Generationen sind eigene
  Archivnamen und Aufbewahrung nötig. Das Handbuch nennt auch
  mögliche unvollständige Backups bei Fehlern. Der im
  untersuchten Quellstand vorhandene Backup-Lock wird innerhalb
  eines Laufs an Generator und Receiver vererbt. Er schützt
  Backup-Zugriffe dieser Teilnehmer. Unabhängige rsync-Jobs auf
  demselben Ziel und andere Anwendungen haben keinen gemeinsamen
  Mechanismus, der die erwartete Ziel-ID bis zum Rename bindet.
  [Backup-Optionen](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/rsync.1.md#L1164) ·
  [Backup-Operationen](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/backup.c#L757) ·
  [Laufspezifische Backup-Sperre](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/backup.c#L80)
- **Q/D · Garantien und Dateisysteme.** Derselbe Dateisystembereich
  erlaubt einen einzelnen Rename, dessen atomare Sichtbarkeit
  vom Dateisystem bereitgestellt wird. Ein Rename mit Ersetzung
  hat keine Ziel-ID-Bedingung. In `robust_rename()` kann
  `EXDEV` je nach Optionen einen Kopier-Fallback auslösen.
  Liegt die Kopie unmittelbar am Zielnamen, können Leser
  Teilinhalte sehen. Mit `--inplace` wird das Zielobjekt selbst
  verändert. Ein Abbruch kann es unvollständig hinterlassen,
  und andere Hardlinks sehen die Änderung. Auch der normale
  Rename ist keine Zusage der Dauerhaftigkeit bei Stromausfall.
  Auf einem SMB-Mount gelten Rename-, Sharing-, Flush- und
  Fehlersemantik des Clients und Servers. rsync über SSH ist
  ein anderer Fall, da am Empfänger dessen Dateisystem-API
  verwendet wird.
  [Rename und Cross-FS-Fallback](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/util1.c#L729) ·
  [`--inplace`](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/rsync.1.md#L1255) ·
  [Staging auf anderem Dateisystem](https://github.com/RsyncProject/rsync/blob/aeec62c85e8246abf515db3af94ffa91237b245b/rsync.1.md#L3075)

## Microsoft SyncToy 2.1

- **D/T · Verfügbarkeit und Methodik.** Keine Installation und kein
  Installationspaket im verfügbaren Projekt-Arbeitsbereich gefunden.
  Der aktuelle Microsoft-Download und seine ursprünglichen
  Binary-URLs lieferten jeweils HTTP 404. Der Wayback-Snapshot
  der Microsoft-Downloadbestätigung verweist auf das ursprüngliche
  x64-Paket. Dieses Paket wurde aus einem Archivabruf der
  ursprünglichen Microsoft-URL ausschließlich in einen lokalen
  Scratch-Ordner geladen. SHA-256 des Archivexemplars
  `54cc8e77eb8205aa4f18d0725f2440fc35e543dc546158695d9954d71a36542a`.
  Der Wert identifiziert das untersuchte Exemplar. Eine
  Authenticode-Vertrauenskette wurde nicht verifiziert.
  SFX/CAB und MSI-Streams wurden statisch ausgepackt. Hilfe und
  PE/CLR-Metadaten wurden gelesen. Die mitgelieferten Bedingungen
  schränken Dekompilierung ein. Es gab daher keine ILSpy-
  Dekompilierung oder Disassemblierung und keinen Programmstart.
  Binärdateien und proprietärer Code sind nicht Bestandteil
  des Berichts.
  [Archivierte Microsoft-Produktseite](https://web.archive.org/web/20191223150927/http://www.microsoft.com/en-us/download/details.aspx?id=15155) ·
  [Archivierte Downloadbestätigung](https://web.archive.org/web/20190910181605/http://www.microsoft.com/en-us/download/confirmation.aspx?id=15155)
- **T · Komponenten.** CLR-Metadaten identifizieren die verwalteten
  Assemblies `SyncToy`, `SyncToyCmd` und `SyncToyEngine` mit
  CLR-Metadatenversion 2.0.50727. Die GUI referenziert Windows
  Forms. Die Engine referenziert den verwalteten File Provider
  des Microsoft Sync Framework. Die mitgelieferten Framework-
  MSIs enthalten einen verwalteten Provider, einen nativen
  `filesyncprovider` und Komponenten für den Metadatenspeicher.
  Die MSI-Metadaten nennen WiX als Erstellungswerkzeug. Das Paket
  weist eine gemischte managed/native Architektur auf. Die
  ursprüngliche Programmiersprache der verwalteten oder nativen
  Module lässt sich daraus nicht belastbar bestimmen. Die
  Assemblymetadaten enthalten getrennte Preview-/Sync-Einstiege,
  Action-Objekte, Provider-Sitzungen und Ereignisse für Konflikte,
  angewendete und übersprungene Änderungen. Aus Namen allein
  folgt keine genaue interne Aufrufreihenfolge.
- **D · Zustand und Plan.** Die mitgelieferte Hilfe
  (`technical.htm`) beschreibt `SyncToyDirPairs.bin` als lokale
  Paarkonfiguration, gespeicherten Snapshot und
  `SyncToy_[ID].dat` in den Wurzeln als Marker für
  Wurzelzuordnung und dynamische Laufwerksbuchstaben. Aus
  diesen Markerdateien allein darf kein Datenbankschema
  abgeleitet werden. `preview.htm` dokumentiert geplante
  Aktionen mit Hervorhebung von Überschreibungen und Löschungen
  und dem Abwählen einzelner Aktionen für den aktuellen Lauf.
  `options.htm` beschreibt einen optionalen Inhaltsvergleich.
  Welche Metadaten und Kriterien im Provider jede einzelne
  Konfliktentscheidung auslösen, blieb offen.
- **D · Modi und Erhalt.** Laut `synchronize.htm` überträgt
  Synchronize neue und geänderte Dateien, Renames und Löschungen
  in beide Richtungen. Echo überträgt sie von links nach rechts.
  Contribute überträgt von links nach rechts einschließlich
  Renames, aber ohne reguläre Löschpropagation. Bei nicht eindeutig
  auflösbaren gleichen Namen kann SyncToy laut `technical.htm`
  beide Varianten über nummerierte Dateien erhalten.
  `options.htm` und `recover.htm` dokumentieren, dass zu
  ersetzende oder zu löschende Dateien standardmäßig in den
  Papierkorb verschoben werden. Die Funktion kann deaktiviert
  werden. Das Verhalten auf SMB ohne geeigneten Papierkorb ist
  daraus nicht abzuleiten.
- **D/T · Fehler- und Austauschgrenzen.** `whatsnew.htm` und die
  Produktseite beschreiben das Markieren bestimmter Dateifehler
  mit Fortsetzung anderer Operationen und einen NAS-Korruptionsfix.
  `cancel.htm` und `viewlog.htm` beschreiben Abbruch bzw.
  Ergebnisprotokoll. Weder diese Hilfe noch die Metadaten
  belegen das konkrete Rename-Verfahren, die Behandlung
  gesperrter Dateien, ein Crash-Journal über den Namespace-Wechsel
  oder eine atomare erwartete Ziel-Datei-ID.
  [Microsoft-Produkt- und Versionshinweise](https://web.archive.org/web/20191223150927/http://www.microsoft.com/en-us/download/details.aspx?id=15155)

## Eigener Systemaufrufversuch

**T · Linux 6.18.64 x86-64, OverlayFS, drei ausschließlich
für den Versuch erzeugte Dateien.** Per Python `ctypes` wurde
`renameat2` mit demselben geöffneten Elternverzeichnis für Quelle
und Ziel aufgerufen. Die Sequenz war deterministisch. Zuerst blieb
der Handle des Originalobjekts offen und ein anderes Objekt mit
denselben Bytes wurde unter den Zielnamen gesetzt. Die
Inode-Identitäten wurden vor und nach jedem Aufruf geprüft.

| Aufruf | Beobachtung |
| --- | --- |
| `RENAME_NOREPLACE` | `EEXIST`. Fremdobjekt blieb am Ziel, die Stage am alten Namen. |
| `RENAME_EXCHANGE` | Erfolg. Die Stage erschien am Ziel. Am Stage-Namen lag danach das Fremdobjekt. Der offene Originalhandle hielt weiter die alte ID. |

Das beobachtete Verhalten betrifft den Systemaufruf auf diesem
Dateisystem. Es war kein Anwendungstest von SyncToy NG, FreeFileSync,
rsync oder SyncToy. Es sagt nichts über Stromausfall oder Ergebnisse auf
NTFS, SMB, NFS oder anderen lokalen Dateisystemen aus.
[Linux-Rename-Spezifikation](https://man7.org/linux/man-pages/man2/rename.2.html)
