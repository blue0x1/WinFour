@echo off
rem winFour: checks the AMD graphics settings and puts back missing ones (C:\ps4\winfour-fix.ps1)
rem Right-click this file and choose "Run as administrator".
net session >nul 2>&1
if errorlevel 1 (
  echo Please right-click this file and choose "Run as administrator".
  pause
  exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File C:\ps4\winfour-fix.ps1
pause
