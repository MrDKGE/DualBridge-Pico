@echo off
setlocal
pushd "%~dp0" || exit /b 1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ".\tools\build-windows.ps1"
set "result=%ERRORLEVEL%"
popd
exit /b %result%
