# Configures and builds Blurry. -Fresh reconfigures from clean, -Install copies the
# plugin into OBS (close OBS first).
param([switch]$Fresh, [switch]$Install, [string]$Config = "RelWithDebInfo")

$root = Split-Path $PSScriptRoot -Parent
$oldRoot = $env:UCRTContentRoot
. $PSScriptRoot\toolchain.ps1

Push-Location $root
try {
    $configure = @("--preset", "windows-x64")
    if ($Fresh) { $configure += "--fresh" }
    # Configuring rebuilds the OBS libraries, so skip it when it has already been done.
    if ($Fresh -or -not (Test-Path "build_x64\blurry.sln")) { & $cmake @configure } else { $global:LASTEXITCODE = 0 }
    if ($LASTEXITCODE -eq 0) { & $cmake --build --preset windows-x64 --config $Config --parallel }
    if ($Install -and $LASTEXITCODE -eq 0) { & $cmake --install build_x64 --config $Config }
    $code = $LASTEXITCODE
} finally {
    Pop-Location
    $env:UCRTContentRoot = $oldRoot
}
exit $code
