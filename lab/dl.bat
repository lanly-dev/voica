@echo off
rem lab/dl.bat — download the latest Voica release binaries into lab/
rem Usage: dl.bat          -> latest release
rem        dl.bat v0.0.3   -> a specific release tag
setlocal

cd /d "%~dp0"

set "TAG=%~1"
if defined TAG (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0dl.ps1" -Tag "%TAG%"
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0dl.ps1"
)
