#!/usr/bin/env bash
set -eu
cd -- "$(dirname -- "$0")"
: "${CROSS_CXX:=x86_64-w64-mingw32-clang++}"
: "${PWSH:=pwsh}"
scratch=$(mktemp -d)
trap 'rm -f -- "$scratch/ntfs-authority.exe"; rmdir -- "$scratch"' EXIT
(
  "$CROSS_CXX" --version
  printf '%s\n' 'Windows x64 cross-build with -Wall -Wextra -Wpedantic -Werror'
  rc=0
  "$CROSS_CXX" -std=c++20 -DUNICODE -D_UNICODE -DNOMINMAX -D_WIN32_WINNT=0x0A00 \
    -municode -Wall -Wextra -Wpedantic -Werror probe.cpp -ladvapi32 \
    -o "$scratch/ntfs-authority.exe" || rc=$?
  printf 'exit=%s\n' "$rc"
  exit "$rc"
) > logs/linux-cross-build.txt 2>&1
(
  rc=0
  "$PWSH" -NoProfile -Command '
    $PSVersionTable.PSVersion.ToString()
    $tokens = $null
    $errors = $null
    [void][System.Management.Automation.Language.Parser]::ParseFile(
        (Join-Path $PWD "run-native.ps1"), [ref]$tokens, [ref]$errors)
    if ($errors.Count) { $errors; exit 1 }
    "Parser OK"
  ' || rc=$?
  printf 'exit=%s\n' "$rc"
  exit "$rc"
) > logs/linux-powershell-parser.txt 2>&1
rc=0
"$PWSH" -NoProfile -Command '
  $ErrorActionPreference = "Stop"
  $credential = [pscredential]::new("fixture", (ConvertTo-SecureString "fixture" -AsPlainText -Force))
  & ./run-native.ps1 -Anchor /tmp/does-not-exist -Peer $credential
' > logs/linux-platform-guard.txt 2>&1 || rc=$?
printf 'exit=%s\n' "$rc" >> logs/linux-platform-guard.txt
test "$rc" -eq 1
grep -q 'Native Windows required' logs/linux-platform-guard.txt
