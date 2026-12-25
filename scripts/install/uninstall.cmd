@echo off
setlocal
if "%BLURRY_TARGET%"=="" set "BLURRY_TARGET=%ProgramData%\obs-studio\plugins\blurry"
"%SystemRoot%\System32\tasklist.exe" /fi "imagename eq obs64.exe" 2>nul | "%SystemRoot%\System32\find.exe" /i "obs64.exe" >nul && (
  echo OBS is running. Close it, then run this again.
  goto :failed
)
echo After this, your webcam shows your real face in OBS.
if "%BLURRY_QUIET%"=="" pause
if exist "%BLURRY_TARGET%\bin\64bit\blurry.dll" rmdir /s /q "%BLURRY_TARGET%"
if exist "%BLURRY_TARGET%\bin\64bit\blurry.dll" (
  echo Could not remove "%BLURRY_TARGET%".
  goto :failed
)
echo Blurry is removed. To delete your saved face as well, delete this folder:
echo   %APPDATA%\obs-studio\plugin_config\blurry
if "%BLURRY_QUIET%"=="" pause
exit /b 0
:failed
if "%BLURRY_QUIET%"=="" pause
exit /b 1
