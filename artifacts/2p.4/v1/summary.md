# 2p.4 | Native Windows-Abnahme vorbereitet

**Stand 23. Dezember 2026 (UTC). Stage A ist noch nicht nativ unter Windows/NTFS verifiziert.**

Der verfügbare Host läuft unter Linux x86-64 auf OverlayFS. Es wurde kein nativer MSVC-Build gestartet und kein Windows-Test ausgeführt. Debug, Release, Abnahmetest A, Abnahmetest B und beide vollständigen lokalen CTest-Läufe stehen aus. Der UNC-/SMB-Test gehört nicht zu diesem Lauf. [Umgebung](environment.md) · [Teststatus](test-results.md)

Der dokumentierte Arbeitsbranch `codex/2c1-unc-smb-tests` stand vor dem Bericht auf `c356623f87a0308386a41e01b1622aa806bc6247`. Alle 29 Quellcode-, Build- und Testeingaben entsprechen dem integrierten Commit `67247bb11b76b8dbaebeb9f02bfd869f2e6a4f96` und dem 2p.1-Manifest. Die Prüfung erfolgte in einem separaten Checkout, der vor Erstellung dieses Berichts sauber war. [Prüfsummen](logs/source-check.txt)

Der 2p.4-Launcher prüft die Umgebung und den Quellstand vor dem Build. Der Lauf legt getrennte Debug- und Release-Builds, Testdaten und Protokolle unter `%LOCALAPPDATA%\synctoy-ng-builds\2p4-…\` an. [Windows-Anleitung](windows-run.md) · [Launcher](run-native.ps1)
