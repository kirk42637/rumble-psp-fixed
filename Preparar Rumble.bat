@echo off
chcp 65001 >nul
title Rumble Racing para PSP
powershell -NoProfile -ExecutionPolicy Bypass -STA -File "%~dp0psp\windows\preparar.ps1" %*
echo.
pause
