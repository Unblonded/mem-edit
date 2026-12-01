@echo off
rem Double-click or run from cmd: same options as build.ps1 (-Debug, -Clean, -Run).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
if errorlevel 1 pause
