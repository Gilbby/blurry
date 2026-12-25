# Sets the toolchain up for this process. Dot-source it: . $PSScriptRoot\toolchain.ps1
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -version "[17.0,18.0)" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$cmake = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if (-not $vs -or -not (Test-Path $cmake)) { Write-Error "Visual Studio 2022 with C++ and CMake was not found."; exit 1 }

# Some PCs have a 64-bit registry entry that points at an incomplete Windows Kits
# folder, and linking then fails with "cannot open file 'ucrtd.lib'". Point at the
# complete SDK folder instead.
$kits = "${env:ProgramFiles(x86)}\Windows Kits\10\"
if (Test-Path "$kits\Lib\10.0.22621.0\ucrt\x64\ucrtd.lib") { $env:UCRTContentRoot = $kits }
