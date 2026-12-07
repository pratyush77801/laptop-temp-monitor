@echo off
rem Makes laptop_monitor.py start by itself (hidden) every time you log in to Windows.
rem Run this once by double-clicking it. Undo it with remove_autostart.bat.
set "HERE=%~dp0"
set "STARTUP=%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup"
(
  echo @echo off
  echo cd /d "%HERE%"
  echo timeout /t 20 /nobreak ^>nul
  echo start "" pyw "%HERE%laptop_monitor.py"
) > "%STARTUP%\laptop_monitor_start.bat"
echo.
echo Done. laptop_monitor.py will now start automatically when you log in.
echo (Also turn on "Run On Windows Startup" in LibreHardwareMonitor's Options menu.)
echo.
pause
