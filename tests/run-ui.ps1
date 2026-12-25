# Tries the lock window. It appears on screen for about half a minute.
param([string]$ObsDir = "C:\Program Files\obs-studio", [string]$Config = "RelWithDebInfo")
$root = Split-Path $PSScriptRoot -Parent
$bin = "$ObsDir\bin\64bit"
$out = "$root\build_x64\ui"
New-Item -ItemType Directory -Force $out | Out-Null
$oldPath = $env:PATH
$env:PATH = "$bin;$oldPath"
$env:QT_PLUGIN_PATH = $bin
try {
    & "$root\build_x64\$Config\ui-test.exe" "$root\data" "$root\tests\data\people" $out
    exit $LASTEXITCODE
} finally {
    $env:PATH = $oldPath
    $env:QT_PLUGIN_PATH = $null
}
