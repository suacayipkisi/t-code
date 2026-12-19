@echo off
rem t-code for Windows: packaging\windows\build.cmd [-Dev] [-Yes] [-Jobs N] (see build.ps1).
rem Runs build.ps1 whatever PowerShell's execution policy is, from cmd, PowerShell or a double-click.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
exit /b %ERRORLEVEL%
