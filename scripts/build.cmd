@echo off
setlocal
cmake -S "%~dp0.." -B "%~dp0..\build-release" -G Ninja -DCMAKE_BUILD_TYPE=Release %*
if errorlevel 1 exit /b 1
cmake --build "%~dp0..\build-release" --parallel 4
exit /b %errorlevel%
