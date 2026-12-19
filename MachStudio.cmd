@echo off
setlocal
pushd "%~dp0" || exit /b 1
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File "%~dp0tools\studio.ps1" %*
set "MAHA_EXIT=%ERRORLEVEL%"
popd
if not "%MAHA_EXIT%"=="0" pause
exit /b %MAHA_EXIT%
