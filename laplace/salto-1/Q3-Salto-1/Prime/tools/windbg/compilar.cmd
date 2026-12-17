@echo off
setlocal
cd /d "%~dp0"
cl /nologo /W4 /O2 /std:c11 /Fe:reverse-kd-pipe.exe pipe_bridge.c ws2_32.lib advapi32.lib
if errorlevel 1 exit /b 1
cl /nologo /W4 /O2 /std:c11 /Fe:transport-test.exe tests\transport_test.c ws2_32.lib
if errorlevel 1 exit /b 1
transport-test.exe
exit /b %errorlevel%
