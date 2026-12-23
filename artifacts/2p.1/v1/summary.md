# 2p.1 | Native Windows-/NTFS-Verifikation

**Blockiert durch fehlenden nativen Testhost.** Windows und MSVC
konnten nicht ermittelt werden. Debug und Release wurden
weder nativ gebaut noch getestet. Beide Stage-A-Abnahmetests
stehen damit in beiden Konfigurationen aus. Das vorgegebene
Kriterium für eine native Verifikation ist nicht erfüllt.

Die vorhandenen Testpfade wurden im lokalen Quellstand
überprüft. Test B verlangt den gezielten Kindprozess-Abbruch
mit Exitcode 73 nach dem Flush. Für eine belastbare spätere
Zuordnung sind ein Quellmanifest, ein nativer Prüfbegleiter
und die erwarteten Log-Marker vorbereitet. Erst ein Lauf
auf Windows/AMD64 mit installiertem MSVC x64 und lokalem
NTFS kann die Abnahme abschließen.

Produktivimplementierung und bestehende Tests wurden für
dieses Arbeitspaket nicht geändert. Es gab keine Installation,
Systemänderung oder Wiederholung eines fehlgeschlagenen Tests.

[Umgebung und Prüflauf](environment.md) · [Teststatus](test-results.md)
