@echo off
rem Extra options go after the name:  Install.cmd -Panel -GoPro
rem Other aircraft instead of the F/A-18C:  Install.cmd -Stage2F16 -Panel   or   Install.cmd -Aircraft <id>
set "AC=-Stage2F18"
echo %* | findstr /i /c:"-Stage2F1" /c:"-Aircraft" >nul && set "AC="
set "DLL="
if exist "%~dp0dcs_guncam.dll" set "DLL=-Dll "%~dp0dcs_guncam.dll""
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %AC% %DLL% %*
pause
