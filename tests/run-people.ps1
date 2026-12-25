# Checks that the locked person stays hidden and guests become clear, several scenes at a time.
param([string]$Config = "RelWithDebInfo", [int[]]$Scenes = 0..10)
$root = Split-Path $PSScriptRoot -Parent
$exe = "$root\build_x64\$Config\people-test.exe"
$out = "$root\build_x64\people"
New-Item -ItemType Directory -Force $out | Out-Null
$jobs = New-Object System.Collections.Queue
$jobs.Enqueue(@("rules", "`"$out`""))
foreach ($size in @(1280, 720), @(640, 480), @(320, 240)) { foreach ($s in $Scenes) { $jobs.Enqueue(@("scene", $s) + $size) } }
# A grainy 160x120 camera with ten pictures a second, at the usual distance and a little closer.
foreach ($zoom in "1", "1.25") { foreach ($s in $Scenes) { $jobs.Enqueue(@("scene", $s, 160, 120, $zoom)) } }
$atOnce = [Math]::Max(1, [Environment]::ProcessorCount - 2)
$running = @(); $names = @(); $bad = 0
while ($jobs.Count -or $running) {
    while ($jobs.Count -and $running.Count -lt $atOnce) {
        $j = $jobs.Dequeue()
        $name = if ($j[0] -eq "rules") { "rules" } else { $j -join "-" }
        $p = Start-Process $exe -ArgumentList (@("`"$root\data`"", "`"$root\tests\data\people`"") + $j) -NoNewWindow -PassThru -RedirectStandardOutput "$out\$name.txt"
        $null = $p.Handle # keeps the exit code readable
        $running += $p; $names += $name
    }
    Start-Sleep -Milliseconds 100
    foreach ($p in $running | Where-Object HasExited) { if ($p.ExitCode -ne 0) { $bad++ } }
    $running = @($running | Where-Object { -not $_.HasExited })
}
$names | ForEach-Object { Get-Content "$out\$_.txt" }
if ($bad) { "$bad failed"; exit 1 }
exit 0
