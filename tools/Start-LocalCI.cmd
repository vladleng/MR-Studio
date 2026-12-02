@echo off
setlocal
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%~dp0Start-LocalCI.ps1" %*
exit /b %ERRORLEVEL%
