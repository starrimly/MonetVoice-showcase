@echo off
setlocal
chcp 65001 >nul
set "PROJECT=%~dp0.."
set "WORK=%PROJECT%\build-release\device-check"
if not defined MONETVOICE_QT_ROOT set "MONETVOICE_QT_ROOT=C:\Qt\6.6.2\msvc2019_64"
set "QTROOT=%MONETVOICE_QT_ROOT%"
if not exist "%QTROOT%\bin\moc.exe" (
    echo Set MONETVOICE_QT_ROOT to the Qt MSVC installation directory.
    exit /b 1
)
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 exit /b 1
if not exist "%WORK%" mkdir "%WORK%"
pushd "%WORK%" || exit /b 1
set "PATH=%QTROOT%\bin;%PATH%"
moc "%PROJECT%\src\audio\StreamAudioPlayer.h" -o moc_player.cpp
if errorlevel 1 goto fail
cl /nologo /O2 /MD /utf-8 /EHsc /std:c++20 /permissive- /Zc:__cplusplus /DNOMINMAX /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DQT_NO_DEBUG /DNDEBUG ^
    /I"%PROJECT%\src" /I"%QTROOT%\include" /I"%QTROOT%\include\QtCore" /I"%QTROOT%\include\QtMultimedia" ^
    "%PROJECT%\tests\DeviceCheck.cpp" "%PROJECT%\src\audio\EchoCanceller.cpp" "%PROJECT%\src\audio\StreamAudioPlayer.cpp" moc_player.cpp ^
    /link /LIBPATH:"%QTROOT%\lib" Qt6Core.lib Qt6Multimedia.lib
if errorlevel 1 goto fail
DeviceCheck.exe %*
set "RESULT=%ERRORLEVEL%"
popd
exit /b %RESULT%
:fail
popd
exit /b 1
