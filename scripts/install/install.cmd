@echo off
setlocal
if "%BLURRY_TARGET%"=="" set "BLURRY_TARGET=%ProgramData%\obs-studio\plugins\blurry"
if not exist "%~dp0blurry\bin\64bit\blurry.dll" (
  echo Extract the whole zip first, then run install.cmd from the extracted folder.
  goto :failed
)
"%SystemRoot%\System32\tasklist.exe" /fi "imagename eq obs64.exe" 2>nul | "%SystemRoot%\System32\find.exe" /i "obs64.exe" >nul && (
  echo OBS is running. Close it, then run this again.
  goto :failed
)
"%SystemRoot%\System32\robocopy.exe" "%~dp0blurry" "%BLURRY_TARGET%" /mir /njh /njs /ndl /nfl /np >nul
if errorlevel 8 (
  echo Could not copy the files to "%BLURRY_TARGET%".
  goto :failed
)
echo Blurry is installed. Start OBS, right-click your webcam, choose Filters and add Blurry.
echo Check the OBS preview before you go live.
if "%BLURRY_QUIET%"=="" pause
exit /b 0
:failed
if "%BLURRY_QUIET%"=="" pause
exit /b 1
