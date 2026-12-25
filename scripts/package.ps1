# Makes release\Blurry-<version>.zip, which installs with a double-click on install.cmd.
param([string]$Config = "RelWithDebInfo")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$version = (Get-Content "$root\buildspec.json" -Raw | ConvertFrom-Json).version
$name = "Blurry-$version"
$stage = "$root\release\$name"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force -Confirm:$false }
$plugin = "$stage\blurry"
New-Item -ItemType Directory -Force "$plugin\bin\64bit", "$plugin\data\licenses" | Out-Null
Copy-Item "$root\build_x64\$Config\blurry.dll" "$plugin\bin\64bit"
Copy-Item "$root\data\*" "$plugin\data" -Recurse
# The compiler leaves this PC's folder names in the file. Overwrite the user name, keeping its length.
$dll = "$plugin\bin\64bit\blurry.dll"
$latin = [Text.Encoding]::GetEncoding(28591)
$name8 = [regex]::Escape((Split-Path $env:USERPROFILE -Leaf))
$text = [regex]::Replace($latin.GetString([IO.File]::ReadAllBytes($dll)), "(?i)(?<=[\\/]Users[\\/])$name8(?=[\\/])", { param($m) "x" * $m.Length })
[IO.File]::WriteAllBytes($dll, $latin.GetBytes($text))
Copy-Item "$root\LICENSE" "$plugin\data\licenses\Blurry-LICENSE.txt"
Copy-Item "$root\.deps\opencv\LICENSE" "$plugin\data\licenses\OpenCV-LICENSE.txt"
Copy-Item "$root\.deps\opencv\etc\licenses\*" "$plugin\data\licenses"
Copy-Item "$PSScriptRoot\install\*" $stage
Copy-Item "$root\README.md" $stage
$zip = "$root\release\$name.zip"
Compress-Archive -Path "$stage\*" -DestinationPath $zip -Force
"{0}  {1:N1} MB  SHA-256 {2}" -f $zip, ((Get-Item $zip).Length / 1MB), (Get-FileHash $zip).Hash
