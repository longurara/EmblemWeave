@echo off
setlocal
chcp 65001 >nul
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0web\c1\play_emblemweave.ps1" %*
if errorlevel 1 pause
