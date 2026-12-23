# 2p.4 v2 | Quellpatch für die native Abnahme

| Merkmal | Wert |
| --- | --- |
| Patch | [source.patch](source.patch) |
| Basis-Commit | `0cf629fdf6cef35f9d88354a63ec0bbc154b67b3` |
| SHA-256 | `4461698cbe559baa5bf97896a5e8f18bd3110158f89a342679af68d32888f9cd` |

Der Patch enthält genau diese drei Dateien.

- `src/snapshot_store.cpp`
- `src/snapshot_store_test_access.h`
- `tests/execution_journal_tests.cpp`

`git apply --check --whitespace=error` war auf einem frischen Export des Basis-Commits erfolgreich. Nach Anwendung stimmten alle drei Dateien bytegenau mit dem uncommitteten 2p.4-v2-Arbeitsstand überein. Die Änderungen an den eigentlichen Quell- und Testdateien sind weiterhin uncommittet.

## Auf Windows übernehmen

Im bestehenden Windows-Checkout in PowerShell ausführen. Die Befehle holen den veröffentlichten Patch über Git in ein neues Verzeichnis und ändern weder den aktuellen Branch noch den Arbeitsbaum vor der Patchprüfung. Weitere lokale Änderungen vor dem Testlauf anhand von `git status` prüfen.

```powershell
$base = '0cf629fdf6cef35f9d88354a63ec0bbc154b67b3'
$paths = @('src/snapshot_store.cpp', 'src/snapshot_store_test_access.h', 'tests/execution_journal_tests.cpp')
git status --short --branch
git diff --quiet $base -- @paths
if ($LASTEXITCODE -ne 0) { throw 'Die drei Patch-Eingabedateien müssen dem Basis-Commit entsprechen.' }

$transfer = (New-Item -ItemType Directory -Path (Join-Path $env:LOCALAPPDATA ('synctoy-ng-2p4-patch-' + [guid]::NewGuid().ToString('N')))).FullName
$zip = Join-Path $transfer 'source-patch.zip'
git fetch origin refs/heads/codex/2c1-unc-smb-tests
if ($LASTEXITCODE -ne 0) { throw 'Fetch fehlgeschlagen.' }
git archive --format=zip "--output=$zip" FETCH_HEAD artifacts/2p.4/v2/source.patch
if ($LASTEXITCODE -ne 0) { throw 'Patch-Export fehlgeschlagen.' }
Expand-Archive -LiteralPath $zip -DestinationPath $transfer -ErrorAction Stop

$patch = Join-Path $transfer 'artifacts\2p.4\v2\source.patch'
$sha256 = '4461698cbe559baa5bf97896a5e8f18bd3110158f89a342679af68d32888f9cd'
if ((Get-FileHash -LiteralPath $patch -Algorithm SHA256).Hash -ne $sha256) { throw 'SHA-256 stimmt nicht überein.' }
git apply --check --whitespace=error $patch
if ($LASTEXITCODE -ne 0) { throw 'Patchprüfung fehlgeschlagen.' }
git apply --whitespace=error $patch
if ($LASTEXITCODE -ne 0) { throw 'Anwendung fehlgeschlagen.' }
git status --short
```

Danach mit der [nativen MSVC-Testanleitung](windows-run.md) fortfahren.
