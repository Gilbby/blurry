# Runs the face tracking tests, camera shapes side by side.
param([string]$Config = "RelWithDebInfo")
$root = Split-Path $PSScriptRoot -Parent
$exe = "$root\build_x64\$Config\core-test.exe"
$bad = 0
$runs = 0..3 | ForEach-Object {
    $p = Start-Process $exe -ArgumentList "`"$root\data`"", "`"$root\tests\data\astronaut.png`"", $_ -NoNewWindow -PassThru `
        -RedirectStandardOutput "$root\build_x64\core-$_.txt"
    $null = $p.Handle # keeps the exit code readable
    $p
}
$runs | ForEach-Object { $_.WaitForExit(); if ($_.ExitCode -ne 0) { $bad++ } }
0..3 | ForEach-Object { Get-Content "$root\build_x64\core-$_.txt" }
if ($bad) { exit 1 }
exit 0
