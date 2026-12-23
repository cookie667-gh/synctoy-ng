# Testergebnisse

Die geprüfte lokale Fassung basiert auf `0cf629fdf6cef35f9d88354a63ec0bbc154b67b3` und enthält die drei uncommitteten Änderungen zur Koordinatorprüfung. Der Patch wurde gegen die Ausgangsdateien angewendet und die drei Resultate wurden bytegenau verglichen. [Quellstand und Patch-SHA-256](logs/source-check.txt)

| Umgebung und Konfiguration | Konfiguration und Build | Tests |
| --- | --- | --- |
| Linux x86-64, GCC 14.2.0, Debug | Erfolgreich | 7 bestanden, 0 fehlgeschlagen, 0 übersprungen |
| Linux x86-64, GCC 14.2.0, Release | Erfolgreich | 7 bestanden, 0 fehlgeschlagen, 0 übersprungen |
| Windows x64, LLVM-MinGW 23.1.8, Debug | Erfolgreich cross-kompiliert und gelinkt | 9 registriert, 0 ausgeführt |
| Windows x64, LLVM-MinGW 23.1.8, Release | Erfolgreich cross-kompiliert und gelinkt | 9 registriert, 0 ausgeführt |
| Windows x64, MSVC und lokales NTFS, Debug | Ausstehend für den korrigierten Stand | Sicherheitsregression, A, B und lokale CTest-Suite ausstehend |
| Windows x64, MSVC und lokales NTFS, Release | Ausstehend für den korrigierten Stand | Sicherheitsregression, A, B und lokale CTest-Suite ausstehend |
| UNC/SMB | Außerhalb dieser Abnahme | Nicht ausgeführt |

CMake und CTest 3.25.2 wurden im Linux-Checkout verwendet. Der explizite Rückgabecode-Check meldete für jede der vier Konfigurationen Exitcode 0 für Konfiguration, Build und den jeweiligen CTest-Aufruf. Windows-CTest wurde ausschließlich mit `-N` zur Auflistung ausgeführt. Die archivierten Build-Ausgaben enthielten keine Compilerwarnungen. Es liegen keine MSVC-Warnungsdaten für die korrigierte Fassung vor. [Konfigurations-, Build- und Testprotokolle](logs/)

Die Suiten `execution_journal_tests`, `directory_scanner_tests`, `snapshot_tests`, `sync_preview_tests`, `preview_cli_tests`, `sync_cli_tests` und `snapshot_store_tests` liefen unter Linux in beiden Konfigurationen erfolgreich. Die Windows-spezifischen Testteile dieser Suiten liefen dabei nicht. Die beiden zusätzlichen Windows-Suiten `ntfs_replacement_regression_tests` und `snapshot_store_unc_tests` wurden nur aufgelistet.

Vor dieser Korrektur meldete der Anwender einen erfolgreichen nativen Debug-Build und den Abbruch von A beim Zugriff auf den Koordinator. Für diesen Lauf wurden keine Rohprotokolle bereitgestellt. Aus der Meldung ergibt sich kein Ergebnis für Release oder B.

## Reproduktionsbefehle der Cloud-Prüfung

Jeweils `Debug` und `Release` für `$config` verwenden. Der Windows-Cross-Build lag jeweils in einem getrennten Build-Verzeichnis und verwendete den LLVM-MinGW-Treiber `x86_64-w64-mingw32-clang++`.

```bash
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE="$config" -DBUILD_TESTING=ON
cmake --build "$build" --parallel 2
ctest --test-dir "$build" --output-on-failure --verbose

cmake -S . -B "$cross_build" -DCMAKE_BUILD_TYPE="$config" -DBUILD_TESTING=ON \
  -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_CXX_COMPILER="$mingw_clangxx"
cmake --build "$cross_build" --parallel 2
ctest --test-dir "$cross_build" -N
```
