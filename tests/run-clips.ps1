# Checks every recording in the clips folder. With photos of you named me*.jpg or me*.png
# there, only you should be hidden; without them, everyone should be. Results go to clips\results, which git ignores.
param([int]$Height = 0, [string]$Config = "RelWithDebInfo")
$root = Split-Path $PSScriptRoot -Parent
$clips = Get-ChildItem "$root\clips" -File -ErrorAction SilentlyContinue | Where-Object Extension -match '^\.(mp4|mkv|mov|avi|wmv)$'
if (-not $clips) { "No recordings in $root\clips yet."; exit 1 }
$me = @(Get-ChildItem "$root\clips\*" -Include "me*.jpg", "me*.png" -ErrorAction SilentlyContinue | ForEach-Object FullName)
$bad = 0
foreach ($c in $clips) {
    $out = "$root\clips\results\$($c.BaseName)$(if ($Height) { "-$Height" })"
    New-Item -ItemType Directory -Force $out | Out-Null
    "--- $($c.Name)"
    & "$root\build_x64\$Config\clip-check.exe" "$root\data" $c.FullName $out $Height @me
    if ($LASTEXITCODE) { $bad++ }
}
if ($bad) { exit 1 }
exit 0
