@echo off
chcp 65001 >nul
net session >nul 2>&1
if %errorlevel% neq 0 (
    echo Requesting Administrator privileges via Windows UAC...
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    if %errorlevel% neq 0 (
        echo Failed to request elevation. Please right-click this file and choose "Run as administrator".
        pause
    )
    exit /b
)
echo Installing .NET 10 SDK and Visual Studio 2022 BuildTools (C++ + Win11 SDK 26100) to C: drive...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install_toolchains.ps1"
echo.
echo Finished. Check install_toolchains.log and install_toolchains.done in "%~dp0".
pause
