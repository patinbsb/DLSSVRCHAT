@echo off
title DLSSVRCHAT - Uninstall / Revert SteamVR
echo.
echo ====================================================================
echo   DLSSVRCHAT v1.0 - Emergency Uninstall / Revert SteamVR
echo ====================================================================
echo.
echo Please make sure SteamVR and VRChat are CLOSED before continuing.
echo This script will cleanly remove DLSSVRCHAT from SteamVR and restore
echo your original SteamVR resolution and settings.
echo.
pause

set "SCRIPT=%~dp0setup.ps1"
if not exist "%SCRIPT%" set "SCRIPT=%LOCALAPPDATA%\DLSSVRCHAT\setup.ps1"
if not exist "%SCRIPT%" (
    echo ERROR: setup.ps1 was not found next to this script or in %LOCALAPPDATA%\DLSSVRCHAT.
    pause
    exit /b 1
)

powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process powershell -Verb RunAs -Wait -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-Command',\"& '%SCRIPT%' -Action Revert; Write-Host ''; Read-Host 'Press Enter to close'\""
