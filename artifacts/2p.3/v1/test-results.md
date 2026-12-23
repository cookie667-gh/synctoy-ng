# 2p.3 | Build- und Testergebnisse

Alle Läufe gingen vom integrierten und bytegenau mit 2p.1
abgeglichenen Quellcommit aus. Der Cloud-Host lief mit Linux
6.18.64 x86-64. Verwendet wurden CMake/CTest 3.25.2, GCC 14.2.0
unter Linux und LLVM-MinGW Clang 23.1.8 für
`x86_64-w64-windows-gnu`. Die Suite wurde mit
`BUILD_TESTING=ON` konfiguriert.

| Plattform | Konfiguration | Build | Testlauf |
| --- | --- | --- | --- |
| Linux | Debug | Erfolgreich, Exitcode 0 | 7/7 CTest-Suites bestanden, Exitcode 0 |
| Linux | Release | Erfolgreich, Exitcode 0 | 7/7 CTest-Suites bestanden, Exitcode 0 |
| Windows x64, Cross-Build | Debug | Erfolgreich kompiliert und gelinkt, Exitcode 0 | 9 Suites registriert, keine ausgeführt |
| Windows x64, Cross-Build | Release | Erfolgreich kompiliert und gelinkt, Exitcode 0 | 9 Suites registriert, keine ausgeführt |
| Windows mit MSVC x64 und lokalem NTFS | Debug und Release | Nicht ausgeführt | Nicht ausgeführt |

Die Linux-Läufe umfassten die bestehenden Regressionstests und
den Stage-A-Journalformat-Test. Die Windows-spezifischen Fälle
**A** (byte-identische Fremddatei) und **B** (Prozessabbruch nach
dem Flush) waren in den Cross-Builds enthalten. Ihre native
Ausführung steht aus, da kein nativer Windows-Testhost
angebunden war. `ctest -N` prüft die Registrierung und meldet
kein Laufzeitergebnis.

- Linux Debug · [Configure](logs/linux-debug-configure.log) · [Build](logs/linux-debug-build.log) · [CTest](logs/linux-debug-ctest.log)
- Linux Release · [Configure](logs/linux-release-configure.log) · [Build](logs/linux-release-build.log) · [CTest](logs/linux-release-ctest.log)
- Windows-Cross Debug · [Configure](logs/windows-debug-configure.log) · [Build](logs/windows-debug-build.log) · [CTest-Registrierung](logs/windows-debug-discovery.log)
- Windows-Cross Release · [Configure](logs/windows-release-configure.log) · [Build](logs/windows-release-build.log) · [CTest-Registrierung](logs/windows-release-discovery.log)

Die Logs enthalten die Befehle und Exitcodes. Zeilenenden und
abschließende Leerzeichen wurden für die Ablage normalisiert.
