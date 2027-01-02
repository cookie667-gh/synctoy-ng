# Nativer v5-Lauf

Vorausgesetzt sind Windows PowerShell 5.1, CMake ab 3.25, Visual Studio mit MSVC x64, ein lokales festes NTFS-Volume sowie zwei dedizierte lokale Standardkonten. Beide Konten müssen unterschiedliche SIDs haben. Verwende keine produktiven Verzeichnisse oder Konten mit administrativen beziehungsweise besonderen Datei- oder Tokenprivilegien.

## Einmaligen Testanker einrichten

Wähle die beiden vorhandenen lokalen Testkonten. Passe die Variablen an und führe den Block in einer **erhöhten** Windows PowerShell aus. Der Block legt ausschließlich einen neuen, eindeutig benannten direkten Unterordner des lokalen Volume-Wurzelverzeichnisses an. Die Eigentümerschaft und vollen Rechte verbleiben in der Bereitstellung bei Administratoren und SYSTEM. Die Autorität darf am Anker Unterordner anlegen, erhält dort aber kein DELETE. Das Gegenkonto erhält Lesen und Ausführen.

```powershell
$ErrorActionPreference = 'Stop'
$authorityAccount = "$env:COMPUTERNAME\SynctoyAuthority"
$peerAccount = "$env:COMPUTERNAME\SynctoyPeer"
$authoritySid = ([Security.Principal.NTAccount]$authorityAccount).Translate([Security.Principal.SecurityIdentifier])
$peerSid = ([Security.Principal.NTAccount]$peerAccount).Translate([Security.Principal.SecurityIdentifier])
if ($authoritySid -eq $peerSid) { throw 'Zwei getrennte Konten erforderlich' }

$volumeRoot = "$env:SystemDrive\"
$disk = New-Object IO.DriveInfo $volumeRoot
if ($disk.DriveType -ne 'Fixed' -or $disk.DriveFormat -ne 'NTFS') { throw 'Lokales NTFS erforderlich' }

$anchor = Join-Path $volumeRoot ('synctoy-v5-fixtures-' + [guid]::NewGuid().ToString('N'))
if (Test-Path -LiteralPath $anchor) { throw 'Unerwartete Namenskollision' }
$admins = New-Object Security.Principal.SecurityIdentifier 'S-1-5-32-544'
$system = New-Object Security.Principal.SecurityIdentifier 'S-1-5-18'
$acl = New-Object Security.AccessControl.DirectorySecurity
$acl.SetAccessRuleProtection($true, $false)
$acl.SetOwner($admins)
$acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($admins, 'FullControl', 'Allow'))
$acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($system, 'FullControl', 'Allow'))
$acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($authoritySid, 'ReadAndExecute,Write', 'Allow'))
$acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($peerSid, 'ReadAndExecute', 'Allow'))
[void][IO.Directory]::CreateDirectory($anchor, $acl)
$anchor
```

Der Anker muss für die beiden Konten von der Volume-Wurzel aus erreichbar sein. Das Gegenkonto darf dort kein wirksames FILE_DELETE_CHILD besitzen. Bei einer Abweichung verwende ein separates Testvolume mit passendem Rechteprofil. Ändere keine bestehende produktive Volume-ACL für diesen Versuch.

## Debug und Release ausführen

Melde dich als **Autoritäts-Testkonto ohne Erhöhung** an und öffne Windows PowerShell 5.1 im v5-Verzeichnis des Repositories. Verwende den oben ausgegebenen Anker. Das Credential wird nur zum lokalen Prozessstart verwendet und nicht in Protokolle geschrieben.

```powershell
$anchor = 'C:\synctoy-v5-fixtures-<GUID-aus-der-Ausgabe>'
$peer = Get-Credential -UserName "$env:COMPUTERNAME\SynctoyPeer" -Message 'Zweites lokales Standardkonto'
.\run-native.ps1 -Anchor $anchor -Peer $peer -Generator 'Visual Studio 17 2022'
```

Für VS 2026 entsprechend `Visual Studio 18 2026` angeben. Der Runner konfiguriert natives MSVC x64 und baut Debug und Release. Er startet pro Konfiguration sieben NTFS-Fälle. Der Ergebnisordner unter `%LOCALAPPDATA%\2p7-v5-<GUID>` enthält `summary.json`, SHA-256, getrennte stdout-/stderr-Dateien, Befehle und Exitcodes. Das Protokoll erfasst bei gezielt beendeten Prozessen den beobachteten Exitcode. Eine erwartete Abweisung im Guard-Test wird als bestanden gewertet, wenn der Exitcode und die erwartete Win32-Diagnose übereinstimmen. Setup- oder Buildfehler lassen ihre Folgetests auf NOT RUN. Der Lauf behält seine Fixtures und Logs. Vor Weitergabe der Logs lokale Pfade und Konto-SIDs prüfen.

| Fall | Bestehenskriterium |
| --- | --- |
| exclusive-replace | SID-getrennte Zugriffsproben werden abgewehrt, der konkurrierende gleichinhaltige Kandidat hat eine andere ID, der einzelne Rename gelingt und der Leser beobachtet nur die erwarteten IDs. |
| foreign-id | Der verwaltete Testinjektor setzt eine andere ID mit denselben Bytes ein. Der vorher gestartete Worker verweigert den Austausch und das fremde Objekt bleibt am Namen. |
| kill-before / kill-after | Authority-Worker und Peer-Leser werden gezielt beendet. Ein neuer Beobachter bestätigt Original beziehungsweise installierte Stage anhand der erwarteten ID. |
| prior-handle-mapping | Ein frischer Schreib-Open wird nach DACL-Entzug abgelehnt. Vorher gewährtes Handle und bestehendes Mapping ändern jeweils ein unterscheidbares Fixture-Byte. |
| hardlink-rejected / reparse-rejected | Die Identitätsprüfung blockiert den zusätzlichen Link beziehungsweise die Junction mit der erwarteten Diagnose. |
