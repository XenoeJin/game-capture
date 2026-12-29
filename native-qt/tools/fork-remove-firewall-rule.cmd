@echo off
rem Game Capture Fork: removes the firewall rule added by fork-add-firewall-rule.cmd.
rem It asks for administrator rights. It never touches the official app's rule.
setlocal
set "RULE=Game Capture Fork WebRTC UDP"
net session >nul 2>&1
if errorlevel 1 (
  echo Asking for administrator rights...
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  exit /b
)
netsh advfirewall firewall delete rule name="%RULE%"
pause
