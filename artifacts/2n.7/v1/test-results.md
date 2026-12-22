# 2n.7 | Prüfprotokoll

## Umgebung und tatsächlich ausgeführte Prüfung

Der verfügbare Cloud-Host ist Linux x86-64. Für diese Prüfung
war kein nativer Windows-/MSVC-x64-Host mit lokalem NTFS
verfügbar. Der statische C++-Syntaxcheck mit installiertem
LLVM-MinGW-Frontend und Windows-Headern endete mit Exitcode 0
und ohne Diagnose. Es gab keine Codegenerierung, kein Linken
und keine Ausführung der Probe. Diese Prüfung weist keinen
erfolgreichen MSVC-Build nach.
[Vollständiges Syntaxprotokoll](logs/static-syntax.txt)

SHA-256 der lokalen Diagnosedateien:

- `CMakeLists.txt` · `08c31b41fb3fdf041f39d6988e9fed95b3d5a1560126d0ddf234c88a41350fcb`
- `txf_target_handle_probe.cpp` · `737b0768f87fa9ce6a978a5970a26c122df77117734d12bfb2d624183bf3d884`
- `run-native.ps1` · `be080e2a3fb6ef3dc5fc9713bfeff4425447ca03ca678b5dad7b30d0060b1ade`

## Native Messwerte

| Konfiguration | Variante | Ziel-Open, ID-Prüfung und Close | Rename / Win32 | Commit oder Rollback | IDs und Zustand am Ende |
| --- | --- | --- | --- | --- | --- |
| Debug | A | Nicht gemessen | Nicht gemessen | Nicht gemessen | Nicht gemessen |
| Debug | B | Nicht gemessen | Nicht gemessen | Nicht gemessen | Nicht gemessen |
| Debug | C | Nicht gemessen | Nicht gemessen | Nicht gemessen | Nicht gemessen |
| Release | A | Nicht gemessen | Nicht gemessen | Nicht gemessen | Nicht gemessen |
| Release | B | Nicht gemessen | Nicht gemessen | Nicht gemessen | Nicht gemessen |
| Release | C | Nicht gemessen | Nicht gemessen | Nicht gemessen | Nicht gemessen |

MSVC-Konfiguration, Build und Lauf sind in beiden
Konfigurationen **ausstehend**. Damit bleiben die vier
Auswertungsfragen unbeantwortet: Erfolg in A, Erfolg in B,
ausschließliches Scheitern in C und Einordnung des ursprünglichen
Win32-Codes 5. Der gemeldete 2n.6-Lauf ist historische Evidenz
aus einem anderen Versuchsaufbau. Er ist keine Messung der
Varianten dieser Tabelle.
[2n.6-Fehleranalyse](../../2n.6/v1/txf-failure-analysis.md) ·
[Kontrollaufbau und Auswertung](summary.md)
