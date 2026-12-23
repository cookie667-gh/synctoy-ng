# Native Abnahme ausführen

Vorausgesetzt sind Windows auf x64, ein festes lokales NTFS-Volume für `%LOCALAPPDATA%`, Git, CMake und CTest ab 3.25 sowie eine vorhandene Visual-Studio-Installation mit MSVC-x64-Tools. Bei Visual Studio 2026 muss CMake den Generator `Visual Studio 18 2026` unterstützen. Der Launcher wählt einen auf dem Rechner verfügbaren passenden Generator. Er installiert keine Komponenten.

In einer Windows-PowerShell mit Git, CMake und CTest im Suchpfad ausführen. Die Befehle legen einen frischen Checkout an und lassen vorhandene Worktrees und Build-Verzeichnisse unberührt.

```powershell
$checkout = Join-Path $env:LOCALAPPDATA ('synctoy-ng-2p4-src-' + [guid]::NewGuid().ToString('N'))
git clone --branch codex/2c1-unc-smb-tests --single-branch https://github.com/cookie667-gh/synctoy-ng.git $checkout
if ($LASTEXITCODE -ne 0) { throw 'Checkout fehlgeschlagen.' }
& (Join-Path $checkout 'artifacts\2p.4\v1\run-native.ps1') -RepoRoot $checkout
```

Der Launcher prüft den Betriebssystemtyp, die Architektur, das lokale Volume, den sauberen Arbeitsbaum, den integrierten Quellcommit und die 29 Prüfsummen. Eine spätere Änderung am Quellstand auf dem Branch stoppt den Lauf. Debug und Release werden separat konfiguriert und gebaut. In jeder Konfiguration folgen auf den Build zuerst A und B, dann die acht lokalen Suiten. Der UNC-Test ist ausgeschlossen. Exitcode 73 wird nur als erwarteter Ausgang des Kindprozesses in B gewertet. Der Test muss seine übrigen Prüfungen ebenfalls bestehen.

Der Launcher gibt den konkreten Laufpfad aus. Unter `%LOCALAPPDATA%\synctoy-ng-builds\2p4-<UTC-Zeitstempel>-<GUID>\logs\` liegen die Umgebung, Prüfsummen, Befehle, Exitcodes, vollständige Standardausgaben und Fehlerausgaben sowie getrennte CTest-JUnit-Berichte für A, B und den lokalen Gesamtlauf. Bei einem Fehler endet der Lauf ohne erneuten Versuch. Der Launcher lässt das Laufverzeichnis bestehen. Die bestehenden Tests verwalten ihren eigenen Fixture-Lebenszyklus.

Für die Auswertung die Protokolle zusammen mit der Angabe des tatsächlich verwendeten Checkouts bereitstellen. Stage A gilt erst nach bestandenen A- und B-Läufen in Debug und Release auf lokalem NTFS als nativ verifiziert.
