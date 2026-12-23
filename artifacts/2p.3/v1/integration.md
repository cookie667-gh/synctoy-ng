# 2p.3 | Herkunft und Verifikation der Integration

1. **Ausgangspunkt** war der Transfercommit
   `d6bbbc4d81f6eff91438699d7b7e452f9862f4af` auf
   `codex/2c1-unc-smb-tests`. Die Quell- und Testverzeichnisse
   einschließlich der CMake-Konfiguration waren identisch zu
   `10479483140470420a768947c8a877d641376475`.
2. **Basis** wurde mit dem vorhandenen Transfer
   `2n.2-from-1047948.patch` und dem nachgelagerten
   `2n.2-assertion-fix.patch` rekonstruiert. Der erste Patch
   wurde auf `CMakeLists.txt`, `include/`, `src/` und
   `tests/` eingeschränkt. Die exakt 22 geänderten Pfade liegen
   alle im 2p.1-Quellmanifest. Die sieben Vorabbilder des
   späteren Stage-A-Patches stimmten mit den dokumentierten
   SHA-256-Werten überein. Commit `df207c60e02d81e18e13300b376b7c62f4a7ccb2`.
3. **Stage A** übernimmt den bereits veröffentlichten
   `stage-a-2p.patch` mit SHA-256
   `3eb6432a9c7c833ccd1cb34f0da112b3eb7e0e3f19bf6761207134431008577f`.
   `git apply --check --index` und `git apply --index` endeten
   mit Exitcode 0. Der Commit enthält exakt die sieben
   angekündigten Dateien. Commit `67247bb11b76b8dbaebeb9f02bfd869f2e6a4f96`.
4. **Referenzabgleich** prüft sowohl die Liste der 29 Eingaben
   als auch die SHA-256-Werte der Git-Blobs und die
   Bytegleichheit mit dem bestehenden lokalen 2p-Arbeitsstand.
   Der integrierte Quellcheckout war vor den Builds sauber.
   Gebaut wurde in separaten Verzeichnissen außerhalb des
   Checkouts.

[Stage-A-Transfer](../../2p/v1/transfer/README.md) ·
[2p.1-Quellmanifest](../../2p.1/v1/source-sha256.json) ·
[Anwendungsprotokoll](logs/transfer-check.txt) ·
[Quellabgleich](logs/source-verification.txt)

Die Integration ändert die Sicherheitsarchitektur nicht. Ein
NTFS-Konfliktlauf verändert das vorhandene Ziel nicht und
schreibt keine neue Snapshot-Generation. UNC/SMB bleibt
schreibgeschützt. Die Funktion zur manuellen Auflösung und
Wiederfreigabe eines gesicherten Konfliktlaufs fehlt weiterhin.
[Bestehender Stage-A-Vertrag](../../2p/v1/implementation.md)
