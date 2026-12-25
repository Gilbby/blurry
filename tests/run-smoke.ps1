# Checks the built plugin inside the installed OBS libraries. OBS itself is not started.
param(
    [string]$ObsDir = "C:\Program Files\obs-studio",
    [string]$Config = "RelWithDebInfo",
    [string[]]$Only = @()
)
$root = Split-Path $PSScriptRoot -Parent
$out = "$root\build_x64\$Config"
$bin = "$ObsDir\bin\64bit"
$work = "$root\build_x64\smoke"
# OBS works out the plugin name by splitting on forward slashes.
$dll = "$out\blurry.dll".Replace("\", "/")
$portrait = "$root\tests\data\astronaut.png"
$people = "$root\tests\data\people"

Remove-Item $work -Recurse -Force -Confirm:$false -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$work\no-shader", "$work\no-model", "$work\no-people" | Out-Null
Copy-Item "$root\data\*" "$work\no-model" -Recurse
Copy-Item "$root\data\*" "$work\no-people" -Recurse
Remove-Item "$work\no-people\models\face_recognition_sface_2021dec.onnx"
Set-Content "$work\no-model\models\face_detection_yunet_2023mar.onnx" "damaged"

$tests = @(
    @("panic", "$root\data"), @("sizes", "$root\data"), @("no-shader", "$work\no-shader"), @("no-model", "$work\no-model"),
    @("no-model", "$work\no-people", "-", "recognition"),
    @("face", "$root\data", $portrait, 160, 120), @("face", "$root\data", $portrait, 320, 240), @("face", "$root\data", $portrait, 1280, 720),
    @("face", "$root\data", $portrait, 3840, 2160), @("saved-key", "$root\data"),
    @("guests", "$root\data", $people, 160, 120), @("guests", "$root\data", $people, 640, 480), @("guests", "$root\data", $people, 1280, 720), @("guests", "$root\data", $people, 3840, 2160)
)
$oldPath = $env:PATH
$env:PATH = "$bin;$oldPath"
$bad = 0
function Start-Test($t) {
    $name = ($t[0], $t[3], $t[4] | Where-Object { $_ }) -join "-"
    $env:BLURRY_TEST_CONFIG = if ($t[0] -in "panic", "saved-key") { "$work\config" } else { "$work\config-$name" }
    $list = @($dll, $t[1], $t[0]) + @($t | Select-Object -Skip 2) | ForEach-Object { "`"$_`"" }
    $p = Start-Process "$out\obs-smoke.exe" -ArgumentList $list -WorkingDirectory $bin -NoNewWindow -PassThru -RedirectStandardOutput "$work\$name.txt" -RedirectStandardError "$work\$name.err"
    $null = $p.Handle # keeps the exit code readable
    @{ Name = $name; Process = $p }
}
function Complete-Test($r) {
    if (-not $r.Process.WaitForExit(100000)) { Stop-Process -Id $r.Process.Id -Force; "FAIL  $($r.Name) did not finish" }
    "--- $($r.Name) (exit $($r.Process.ExitCode))"
    Get-Content "$work\$($r.Name).txt"
    if ($r.Process.ExitCode -ne 0) { $script:bad++ }
}
try {
    # The face tests are about timing, so each runs alone. The rest can share the computer.
    $groups = @(, @("panic", "sizes", "no-shader", "no-model")) + @(, @("saved-key"))
    foreach ($g in $groups) {
        $running = $tests | Where-Object { $g -contains $_[0] -and (-not $Only -or $Only -contains $_[0]) } | ForEach-Object { Start-Test $_ }
        foreach ($r in $running) { Complete-Test $r }
    }
    $tests | Where-Object { $_[0] -in "face", "guests" -and (-not $Only -or $Only -contains $_[0]) } | ForEach-Object { Complete-Test (Start-Test $_) }
} finally {
    $env:PATH = $oldPath
    $env:BLURRY_TEST_CONFIG = $null
}
if ($bad) { exit 1 }
exit 0
