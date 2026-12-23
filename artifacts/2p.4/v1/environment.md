# Geprüfte Umgebung

| Merkmal | Ergebnis |
| --- | --- |
| Ausführungshost | Linux x86-64 |
| Dateisystem am Checkout | OverlayFS |
| Native Windows- und NTFS-Testumgebung | Nicht erreichbar |
| MSVC x64, Visual Studio Build Tools | Auf dem Linux-Host nicht verfügbar |
| CMake und CTest unter Windows | Versionen ausstehend |
| Arbeitsbranch vor dem Bericht | `codex/2c1-unc-smb-tests` bei `c356623f87a0308386a41e01b1622aa806bc6247` |
| Quellstand für die Abnahme | `67247bb11b76b8dbaebeb9f02bfd869f2e6a4f96` |
| Integrität | 29 von 29 Eingaben stimmen mit Commit und 2p.1-Manifest überein |

Die älteren Launcher `artifacts/2p/v1/run-native.ps1` und `artifacts/2p.1/v1/run-native.ps1` waren im ursprünglichen lokalen Arbeitsbaum verfügbar. Im geprüften GitHub-Stand waren sie nicht versioniert. Die Ausführungshinweise und Quellprüfsummen aus 2p.1 sowie die Build- und Integrationsberichte aus 2p.3 wurden abgeglichen. Der neue Launcher verwendet das veröffentlichte 2p.1-Manifest und verlangt separate Nachweise für A und B sowie acht lokale CTest-Suiten je Konfiguration. Er schließt den UNC-Test ausdrücklich aus.

[Host- und Branchprüfung](logs/environment-check.txt) · [2p.1-Manifest](../../2p.1/v1/source-sha256.json) · [2p.3-Bericht](../../2p.3/v1/summary.md)
