# 2p.1 | Native Build- und Testergebnisse

Keiner der folgenden Befehle konnte auf einem nativen Windows-
und NTFS-Host gestartet werden. Ein fehlender Exitcode
bedeutet, dass der jeweilige Prozess nicht gestartet wurde.

| Vorgang | Debug | Release |
| --- | --- | --- |
| Native Konfiguration mit MSVC x64 und `BUILD_TESTING=ON` | Nicht ausgeführt, kein Exitcode | Nicht ausgeführt, kein Exitcode |
| Vollständiger Build | Nicht ausgeführt, kein Exitcode | Nicht ausgeführt, kein Exitcode |
| Vollständiges CTest | Nicht ausgeführt, kein Exitcode | Nicht ausgeführt, kein Exitcode |
| A · `ntfs_replacement_regression_tests` | Nicht ausgeführt, kein Exitcode | Nicht ausgeführt, kein Exitcode |
| B · `sync_cli_tests` | Nicht ausgeführt, kein Exitcode | Nicht ausgeführt, kein Exitcode |

**Blockerklasse:** fehlende native Testumgebung und fehlender
Zugriff vom Windows-Host auf den vollständigen Stage-A-Quellstand.
Es gab keinen beobachteten Buildfehler, Testfehler oder
nicht reproduzierbaren nativen Lauf. Die frühere Linux- und
Cross-Build-Evidenz bleibt separat im [2p-Bericht](../../2p/v1/test-results.md).

### Abnahmepunkte aus den bestehenden Tests

- **A:** Ein unabhängiger Prozess setzt eine neue Datei mit
  gleichen Bytes und anderer Datei-ID unter den genehmigten
  Zielnamen. Die Suite prüft die fremde ID, die unveränderte
  Zieldatei, die vollständige Konfliktkopie und das unveränderte
  `CURRENT`. Der native Log muss den spezifischen Marker
  `PASS: Stage A foreign same-content target` enthalten.
- **B:** Der Kindprozess muss über den gezielten Abbruch nach
  dem Daten-Flush mit Code **73** enden. Danach muss die
  Wiederaufnahme ein gleichinhaltiges Artefakt mit fremder ID
  verweigern und das Originalartefakt bestätigen. Der Test
  prüft Zielinhalt und `CURRENT` und protokolliert
  `PASS: Stage A crash after flush` erst danach. Ein normaler
  Fehler oder ein vorzeitiges Ende erfüllt das Kriterium nicht.

Der Begleiter schreibt stdout, stderr, JUnit und Exitcodes
je Konfiguration und für A und B einzeln. Nach einem
fehlgeschlagenen vollständigen CTest-Lauf wird dieselbe
Konfiguration nicht automatisch erneut ausgeführt. Die andere
Konfiguration verwendet eigene Verzeichnisse. Es liegen
bislang nur [Umgebungsdaten](logs/environment-check.txt) vor.
