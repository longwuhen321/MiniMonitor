@echo off
setlocal
pushd "%~dp0" || exit /b 1
set "obj=%TEMP%\MiniMonitor-%RANDOM%-%RANDOM%.o"
windres.exe -i app.rc -o "%obj%" -O coff
if errorlevel 1 exit /b 1
g++.exe -std=c++17 -O2 -s -static -municode -mwindows -DUNICODE -D_UNICODE -DNOMINMAX -D_WIN32_WINNT=0x0A00 -finput-charset=UTF-8 -fexec-charset=UTF-8 -Wall -Wextra main.cpp monitor.cpp renderer.cpp "%obj%" -o MiniMonitor.exe -lgdiplus -lgdi32 -lpdh -ldxgi -liphlpapi -lcomctl32 -lntdll
set "result=%ERRORLEVEL%"
del /q "%obj%"
popd
exit /b %result%
