# 2p.1 | Testumgebung

Die erreichbare Cloud-Umgebung meldet Linux 6.18.64 x86-64.
Das Arbeitsverzeichnis liegt auf OverlayFS. Es gibt keinen
angebundenen nativen Windows-Host mit Zugriff auf den lokalen
Stage-A-Quellstand. Die Cloud-Desktop-Funktion gehört zu diesem
Linux-Host. In der verfügbaren Shell lagen weder `cl.exe`
noch `vswhere.exe` bereit.
[Zeitgestempelte Umgebungsprüfung](logs/environment-check.txt)

| Vorgabe | Aktueller Befund |
| --- | --- |
| Windows-Version und Architektur | Ohne nativen Windows-Host nicht ermittelt |
| Visual Studio und MSVC x64 | Ohne nativen Windows-Host nicht ermittelt |
| Windows-CMake und CTest | Ohne nativen Windows-Host nicht ermittelt |
| Neues Build-Verzeichnis unter `%LOCALAPPDATA%` | Nicht angelegt |
| Lokales NTFS für Build und Test-Fixtures | Nicht verifiziert. Die Cloud verwendet OverlayFS. |

Der vorhandene Cloud-Checkout steht auf dem Arbeitsbranch mit Basis
`d52241ce57a4e00c50bb7b313af994fdb0bcf6fc`. Die geprüften Stage-A-Quellen
und Testdateien liegen lokal uncommittet vor. GitHub-Commit
`4443f3023459bad4d3368df55edb97a146c4807b` enthält den 2p-Bericht,
aber nicht den vollständigen zu prüfenden Quellstand.
Das [Quellmanifest](source-sha256.json) erfasst die Prüfsummen
von CMake-Einstieg, Quellen, Headern und Tests nach Normalisierung
von CRLF zu LF. Es enthält keine Quelltexte.

## Vorbereiteter nativer Prüfablauf

Der lokale Begleiter `run-native.ps1` prüft das Quellmanifest vor
der Konfiguration. Er ermittelt per `vswhere` installierte
Visual-Studio-Instanzen mit C++-x64-Werkzeugen und wählt den
höchsten zur vorhandenen CMake-Version passenden Generator.
Er legt erst auf einem Windows-Host ein neues, in UTC
gekennzeichnetes Laufverzeichnis unter
`%LOCALAPPDATA%/synctoy-ng-builds/2p1-*` an. Debug und Release
erhalten getrennte Build- und Fixture-Verzeichnisse. Der
Begleiter verlangt ein festes NTFS-Volume, lehnt Reparse Points
im Ausgabepfad ab und prüft Compiler-ID, Architektur und
Cross-Compilation-Status anhand der CMake-Konfiguration.

Die Build- und Testbefehle müssen aus dem vollständigen lokalen
Stage-A-Quellstand ausgeführt werden. Der Prüfablauf installiert
keine Werkzeuge, startet keine CI und konfiguriert keine
UNC-Testfreigabe. Der Windows-Begleiter wurde in der
Linux-Umgebung nicht ausgeführt.
