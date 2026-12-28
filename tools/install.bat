@echo off
rem Install OpenWrt on a Comtrend / Jio JRDU4311 from Windows, no serial cable.
rem Double-click this file. It runs install.ps1 (in the same folder) as
rem Administrator, which it needs for the VLAN change. Keep jrdu4311-bank.img,
rem jrdu4311-bank.img.md5 and install-from-stock.sh in this folder too (they
rem come together in the release).
rem
rem Read the README (Risks, Install, Recovery) first. You type the stock root
rem password when ssh asks; the default for this model is in the README.

setlocal
net session >nul 2>&1
if %errorlevel% neq 0 (
  echo Asking for Administrator...
  powershell -NoProfile -Command "Start-Process -Verb RunAs -FilePath '%~f0' -ArgumentList '%*'"
  exit /b
)

powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %*
echo.
pause
