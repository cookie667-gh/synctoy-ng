# 2p.4 v2 | Windows-Koordinator-Sicherheitsprüfung

**Die Korrektur ist für die native Abnahme vorbereitet.** Auf dem Windows-Rechner des Anwenders lief der Debug-Build. Abnahmetest A brach mit `cannot read conflict coordinator security: Access is denied.` ab. Dieser Befund bezieht sich auf den vorherigen Quellstand. Für die korrigierte Fassung stehen MSVC Debug und Release, die Sicherheitsregression und die Abnahmetests A und B noch aus.

Die Meldung stammt aus dem fehlgeschlagenen `ReOpenFile`-Aufruf vor `GetSecurityInfo`. Microsoft verlangt für `ReOpenFile` einen mit `CreateFile` erzeugten Eingabe-Handle. Das Koordinator-Handle stammt hier aus `NtCreateFile`. Der Vertragsverstoß ist im Code belegt. Ob er unter Windows die konkrete Zugriffsverweigerung ausgelöst hat, ist offen. Eine DACL, die `READ_CONTROL` wirksam verweigert, kann auch die korrigierte Öffnung verhindern. [Technische Analyse](implementation.md)

Die lokale Korrektur öffnet den Koordinator handle-relativ für den Sicherheitslesezugriff. Sie prüft den geöffneten Objekttyp und die Identität erneut und wendet dieselben Besitzer- und DACL-Regeln an. Drei Dateien sind betroffen. Die Quell- und Teständerungen bleiben uncommittet im separaten Cloud-Arbeitscheckout. Die Berichte und Buildprotokolle sind davon getrennt.

[Testergebnisse](test-results.md) · [Native Verifikation](windows-run.md)
