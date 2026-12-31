# 2p.7 v1 | Konfliktübersicht und Überspringen

**Teilstand.** Die Konfliktübersicht und das explizite Überspringen sind implementiert. Die mutierenden Entscheidungen „Quelle übernehmen“ und „Ziel übernehmen“ sowie deren Auflösungsnachweis und Transaktions-Recovery sind offen. Die Konfliktkopie bleibt gesperrt und erhält durch Überspringen keine neue Baseline.

## Basis und Anwendung

Der angegebene Commit `26fe016fef094f0ff1e2558688c77f31a8581cb3` ist Vorfahr von `main` bei `e1987ddd931994e9a5bfaa645c82b753e1dd8251`. Dazwischen änderten sich nur Artefaktdateien. Der bereitgestellte Wellenpatch hatte 85.307 Bytes und SHA-256 `7fd7108c69d7fee82c956808df9952b093eecf4147899236bba4618c9c05825c`. Er ließ sich nach `git apply --check` auf den frischen Checkout anwenden.

Den [2p.7-Patch](conflict-review-and-skip.patch) erst nach dem Wellenpatch anwenden. `git apply --check --whitespace=error` und die bytegenaue Reproduktion der vier 2p.7-Dateien gelangen auf diesem Stand. Die Implementierung bleibt uncommittet. Andere Checkouts wurden nicht verändert.

## Umfang und Blocker

`src/main.cpp` zeigt im vorhandenen Preview- und Recovery-Ablauf Konfliktpfad, Versionsevidenz, Baseline, Größen, Zeitstempel und verfügbare SHA-256-Digests an. `recover <store> <coordinator> --skip-conflict <run-id>` verlangt die ID des offenen Konfliktlaufs. Der Exitcode 5 lässt den Konflikt ausdrücklich offen. Der Befehl erzeugt weder einen Journalübergang noch ein Cleanup-Recht. Die CLI-Tests wurden in `tests/preview_cli_tests.cmake` und `tests/sync_cli_tests.cmake` ergänzt. `docs/conflict-review.md` dokumentiert die Bedienung.

Der konkrete Blocker für eine vollständige Transaktion ist die fehlende sichere NTFS-Ersetzung im geprüften Ausführungspfad. `ExecutionStaging::install()` und `perform_installation()` blockieren Ersetzung auf Windows ausdrücklich. Der vorhandene Rename für Neuanlagen ist No-Replace. Er kann keinen belegten Zielnamen unter der Bedingung austauschen, dass dieser noch auf eine erwartete Datei-ID zeigt. Die nativen Share-Mode-Messungen zeigen, dass der Ziel-Guard zugleich die eigene Ersetzung blockiert. Eine Lockerung würde konkurrierende Namensänderungen zulassen. Der Linux-Pfad verwendet einen anderen Mechanismus. Er liefert keine entsprechende Windows-Garantie. [NTFS-Ersetzungsanalyse](../../2n.4/v1/summary.md)

`secured` bestätigt nur die gesicherte Konfliktkopie. Der vorhandene Journalzustand darf daher weder als Auflösungsnachweis dienen noch die Orphan-Sperre aufheben. Für beide mutierenden Entscheidungen fehlt ein geprüftes Austausch- und Recovery-Protokoll. Ein zweistufiges No-Replace-Verfahren müsste unter anderem eine vorübergehende Abwesenheit des Zielnamens, Konkurrenzkollisionen und die Zustände nach jeder einzelnen Umbenennung nachweisbar behandeln. Eine erfolgreiche abschließende Inventarprüfung allein kann diese Lücke nicht schließen.

[Testbericht](test-report.md) · [SHA-256-Datei](conflict-review-and-skip.patch.sha256)
