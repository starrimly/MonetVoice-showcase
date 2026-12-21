@echo off
chcp 65001 >nul
cd /d "%~dp0"
set "PATH=C:\Qt\6.6.2\msvc2019_64\bin;%PATH%"
if not exist "build-release\MonetVoice.exe" (
    echo [MonetVoice] Binary not found, building Release first...
    call "scripts\build.cmd"
    if errorlevel 1 (
        pause
        exit /b 1
    )
)
start "" "build-release\MonetVoice.exe"
