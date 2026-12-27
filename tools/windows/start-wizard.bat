@echo off
chcp 65001 >nul 2>&1
title Meizu 21 iOS 16.5 Dual-Boot Flashing Wizard
set "HERE=%~dp0"
if exist "%HERE%tools\windows\meizu21-wizard.ps1" (
    set "SCRIPT=%HERE%tools\windows\meizu21-wizard.ps1"
) else if exist "%HERE%meizu21-wizard.ps1" (
    set "SCRIPT=%HERE%meizu21-wizard.ps1"
) else (
    echo [FAIL] Cannot find meizu21-wizard.ps1. Please extract the complete archive first.
    pause
    exit /b 1
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT%" %*
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" (
    echo.
    echo Wizard exited with code %RC%.
    pause
)
exit /b %RC%
