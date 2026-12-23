# 2p.4 v7 | Nicht unterstützter ACE-Typ

Laut nativem Debug-Lauf für v6 bestanden reguläre ACL, FILE_ADD_FILE und FILE_DELETE_CHILD. Der XA-Fall brach vorher beim SDDL-Konverter ab. XA bezeichnet einen Allow-Callback-ACE. Der konkrete Ausdruck `Exists @User.SynctoyProbe` ist der verdächtige Teil. Die bisherige Ausgabe enthält keinen Win32-Fehlercode. Die genaue Ursache der nativen Parserablehnung ist daher nicht bestätigt. [Microsoft zu bedingten ACEs und SDDL](https://learn.microsoft.com/en-us/windows/win32/secauthz/security-descriptor-definition-language-for-conditional-aces-)

Die v7-Fixture baut eine ACL im Speicher auf und verwendet den Typ `ACCESS_ALLOWED_CALLBACK_ACE_TYPE`. Sie reicht die ACL über den bestehenden Testzugang an dieselbe Produktionsprüfung weiter und verlangt deren spezifische Ablehnung. Die Windows-Aufrufe zur Fixture-Erzeugung melden bei Fehlern Operation und Win32-Code. Die Fixture prüft die Ablehnung des ACE-Typs ohne Installation der ACL auf NTFS und ohne Auswertung einer Conditional-ACE-Bedingung. Die übrigen Fälle und die v6-Prüfungen zum unveränderten Basisjournal bleiben bestehen.

Windows-x64-Debug-Cross-Build des Testziels erfolgreich. Der Patch ließ sich auf die v6-Testdatei anwenden und reproduzierte die lokale v7-Datei bytegenau. Der native MSVC-/NTFS-Lauf von `--ntfs-coordinator-security` und der Nachweis, dass alle fünf Fälle bestehen, stehen aus.

[Patch auf Basis v6](v7-test-fix.patch) · [SHA-256](v7-test-fix.patch.sha256)
