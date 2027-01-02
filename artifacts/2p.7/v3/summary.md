# 2p.7 v3 – Nativer NTFS-Prüflauf

## Git-Befund

Ein Klon mit `--no-checkout` reproduziert auf Linux alle beschriebenen Merkmale: HEAD `0ebda991f6008855bf29da0c6ec52d402534ea61`, 188 Pfade im Commit-Tree, ausschließlich `.git` im Arbeitsverzeichnis, kein Index und 188 vorgemerkte Löschungen. Die unmittelbare Ursache ist der fehlende Checkout. Git vergleicht den leeren Index mit dem Commit und zeigt deshalb Löschungen. Welcher frühere Befehl den Checkout übersprungen oder vorzeitig beendet hat, lässt sich ohne das ursprüngliche Befehlsprotokoll nicht feststellen. Die frühere PowerShell-Fehlerbehandlung bleibt eine mögliche Erklärung für einen vorzeitigen Abbruch.

Der Runner klont vollständig und nutzt normale detached Checkouts. Er prüft für die Git-Arbeitsschritte den Exitcode und verifiziert HEAD, Indexeinträge, die Existenz der getrackten Dateien und den Porcelain-Status. Auf der Patch-Basis sind 184 Dateien vorhanden. Nach dem Anwenden ist ausschließlich der Prüfstand im Arbeitsbaum geändert. Die Patchdatei wird direkt aus dem Git-Blob geschrieben. Der verifizierte SHA-256 lautet `133d2c502a1de9159dc5efe3dd9f2e3024c8b107261f17bce476527779e854e0`. stdout und stderr werden bytegetreu in getrennte Dateien geschrieben und allein der Exitcode entscheidet über Erfolg oder Fehler eines Git-Befehls.

## Aufruf ohne Codex-CLI

Windows PowerShell 5.1, Git, CMake und Visual Studio mit MSVC x64 müssen installiert sein. Der Runner erkennt Visual Studio 2019, 2022 oder 2026 per vswhere und wählt den passenden x64-Generator. Das CMake-Projekt erzwingt natives MSVC x64. Der Ergebnisordner muss auf lokalem NTFS liegen. Unter einem normalen Benutzerkonto aus dem v3-Verzeichnis ausführen.

```powershell
powershell.exe -NoProfile -File .\run-native.ps1
```

Der Runner legt pro Aufruf ein eigenes `2p7-<GUID>`-Verzeichnis unter `%LOCALAPPDATA%` an. Alternativ kann per `-OutputRoot` ein kurzer lokaler Pfad angegeben werden. `-PrepareOnly` führt Clone, Integritätsprüfungen und Patch-Anwendung ohne Build und Tests aus. Der Quellstand für die Tests ist `c838566b7d61e08e88714f6c7f7ba9dd65ea1336` plus verifiziertem v2-Patch. Alle Kommandoausgaben und Exitcodes stehen unter `logs/`. Probe-Artefakte und `results.json` bleiben im jeweiligen Konfigurations- und Fallordner erhalten. `summary.json` enthält den Ausgang je Schritt. Ein Fall erhält PASS nur bei Exitcode 0 und einem passenden, abgeschlossenen Controller-Eintrag in der NTFS-Ergebnisdatei. FAIL kennzeichnet einen gescheiterten Schritt. NOT RUN kennzeichnet einen nicht begonnenen Schritt. SKIP ist für ausdrücklich übersprungene Tests reserviert, hier sind alle sechs nativen Läufe verpflichtend.

## Verifikation in der verfügbaren Umgebung

| Prüfung | Ergebnis |
| --- | --- |
| Linux x86_64, Git 2.56.1, PowerShell 7.5.4, vollständiger `-PrepareOnly`-Lauf mit Leerzeichen im Ausgabepfad | PASS |
| Git-Meldungen auf stderr, normaler vollständiger Checkout, Patch-Hash und `git apply --check` | PASS |
| Reproduktion des fehlenden Index mit separatem `--no-checkout`-Klon | PASS |
| Native Ausführung auf Linux erwartungsgemäß abgewiesen | PASS |
| LLVM-MinGW Windows-x64-Kompilierung des tatsächlich angewendeten Prototyps | PASS |
| Windows PowerShell 5.1, MSVC Debug und Release, drei NTFS-Fälle je Konfiguration | NOT RUN |

Linux-Protokolle liegen unter `logs/`, die rohen Git-Streams im dortigen Archiv. Der Wert `_MSC_FULL_VER=0` beim Cross-Build ist ein Platzhalter für die Compileranzeige des Prüfstands. Native Testzahlen **0 PASS, 0 FAIL, 0 SKIP, 6 NOT RUN**.

## Sicherheitsgrenze

Die zwei Umbenennungen lassen eine sichtbare Lücke am Zielnamen. Der native Versuch soll zeigen, dass eine fremde, auch byte-identische Datei in dieser Lücke erhalten bleibt und die Installation scheitert. Der überlebende Controller hält die Vergleichs-IDs im Speicher. Ein Worker-Abbruch prüft daher nur den Wiederanlauf in diesem Prüfstand. Ein vollständiger Anwendungsneustart mit persistentem Auflösungsnachweis, atomare Identitätsbindung bei durchgehend belegtem Zielnamen und Stromausfallsicherheit sind weiterhin offen.
