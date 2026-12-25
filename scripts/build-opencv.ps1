# Downloads and builds the static OpenCV libraries Blurry uses, into .deps\opencv.
# IPP is off because its licence does not allow use in a GPL plugin.
param([string]$Version = "4.14.0", [int]$Jobs = 5)

$root = Split-Path $PSScriptRoot -Parent
$deps = "$root\.deps"
$oldRoot = $env:UCRTContentRoot
. $PSScriptRoot\toolchain.ps1
$ProgressPreference = "SilentlyContinue"
$zip = "$deps\opencv-$Version.zip"
$src = "$deps\opencv-$Version"

New-Item -ItemType Directory -Force $deps | Out-Null
if (-not (Test-Path $zip)) {
    Invoke-WebRequest "https://github.com/opencv/opencv/archive/refs/tags/$Version.zip" -OutFile "$zip.part" -UseBasicParsing
    Move-Item "$zip.part" $zip
}
"opencv zip sha256: " + (Get-FileHash $zip -Algorithm SHA256).Hash
if (-not (Test-Path "$src\CMakeLists.txt")) { & $cmake -E chdir $deps $cmake -E tar xf $zip }

$off = "WITH_IPP","WITH_ITT","WITH_OPENCL","WITH_OPENCLAMDFFT","WITH_OPENCLAMDBLAS","WITH_OPENCL_D3D11_NV","WITH_DIRECTX",
       "WITH_FFMPEG","WITH_GSTREAMER","WITH_ADE","WITH_EIGEN","WITH_LAPACK","WITH_TIFF","WITH_WEBP","WITH_OPENJPEG","WITH_JASPER",
       "WITH_OPENEXR","WITH_VTK","WITH_QUIRC","WITH_OBSENSOR","WITH_FLATBUFFERS","WITH_AVIF","BUILD_SHARED_LIBS","BUILD_WITH_STATIC_CRT",
       "BUILD_TESTS","BUILD_PERF_TESTS","BUILD_EXAMPLES","BUILD_DOCS","BUILD_JAVA","BUILD_opencv_apps","BUILD_opencv_python3" | ForEach-Object { "-D$_=OFF" }
& $cmake -S $src -B "$src\build" -G "Visual Studio 17 2022" -A "x64,version=10.0.22621" `
    "-DBUILD_LIST=core,imgproc,dnn,objdetect,imgcodecs,videoio" "-DCMAKE_INSTALL_PREFIX=$deps\opencv" @off
if ($LASTEXITCODE -eq 0) { & $cmake --build "$src\build" --config Release --target install --parallel $Jobs -- /v:minimal /nologo }
$code = $LASTEXITCODE
$env:UCRTContentRoot = $oldRoot
exit $code
