@echo off
rem Game Capture Fork: adds a Windows Firewall rule that allows inbound UDP for the fork's own
rem program, so viewers can connect directly. Put this file beside game-capture.exe and run it.
rem It asks for administrator rights. It never touches the official app's rule.
setlocal
set "EXE=%~dp0game-capture.exe"
set "RULE=Game Capture Fork WebRTC UDP"
if not exist "%EXE%" (
  echo game-capture.exe was not found beside this file:
  echo   %~dp0
  pause
  exit /b 1
)
net session >nul 2>&1
if errorlevel 1 (
  echo Asking for administrator rights...
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
netsh advfirewall firewall delete rule name="%RULE%" program="%EXE%" >nul 2>&1
netsh advfirewall firewall add rule name="%RULE%" dir=in action=allow program="%EXE%" protocol=UDP enable=yes profile=any
if errorlevel 1 (
  echo.
  echo The rule could not be added.
) else (
  echo.
  echo Done. Rule "%RULE%" now allows inbound UDP for:
  echo   %EXE%
)
pause
