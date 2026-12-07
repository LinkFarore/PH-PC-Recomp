@echo off
rem Double-click to build the PC port from your own Phantom Hourglass (USA) ROM.
rem (Runs BUILD-WINDOWS.ps1; PowerShell's script policy is bypassed for this one script only.)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0BUILD-WINDOWS.ps1" %*
