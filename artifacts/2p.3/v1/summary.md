# 2p.3 | Stage A in den Arbeitsbranch integriert

Die verifizierte ältere Quellcodebasis liegt im Commit `df207c60e02d81e18e13300b376b7c62f4a7ccb2`.
Darauf wurde der veröffentlichte Stage-A-Patch unverändert angewendet.
Der Integrationscommit lautet `67247bb11b76b8dbaebeb9f02bfd869f2e6a4f96`.

Die Basis fügt 15 Dateien hinzu und aktualisiert 7. Der Stage-A-Commit
ändert sieben dieser 22 Dateien. Enthalten sind die erforderlichen
Scanner-, Snapshot-, Ausführungs-, Staging- und Recovery-Komponenten,
die CLI-Integration und die zugehörigen Tests. Frühere
Transfer-Dokumente, temporäre Dateien und Build-Artefakte gehören
nicht zur übernommenen Quellbasis.

Patch-SHA-256, der Check der sieben Patch-Eingabedateien und
`git apply --check --index` waren erfolgreich. Alle 29
Quellcode- und Testeingaben im integrierten Commit stimmen
bytegenau mit dem getesteten 2p.1-Referenzstand überein.
[Integrationsnachweis](integration.md) · [Prüfsummen](logs/source-verification.txt)

Die native Windows-/NTFS-Abnahme bleibt separat ausstehend.
Die Übereinstimmung mit 2p.1 bezieht sich auf den Quellstand.
2p.1 hat keine native Testausführung nachgewiesen.
[Test- und Build-Ergebnisse](test-results.md)

Die Integration fand in einem zuvor sauberen separaten Checkout statt.
Der ursprüngliche lokale Arbeitsbaum mit seinen uncommitteten
Änderungen wurde nicht überschrieben. Beide Quellcommits wurden
in Reihenfolge auf dem bestehenden Arbeitsbranch vorbereitet.
