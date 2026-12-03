@echo off
rem Unregisters and removes the driver. Run as Administrator.
setlocal
net session >nul 2>&1
if errorlevel 1 (
  echo Right-click uninstall.bat and choose "Run as administrator".
  pause
  exit /b 1
)
set "DEST=%ProgramFiles%\Fifine Ampli ASIO"
set "DEST86=%ProgramFiles(x86)%\Fifine Ampli ASIO"

if exist "%DEST%\FifineAmpliASIO.dll" (
  regsvr32 /u /s "%DEST%\FifineAmpliASIO.dll"
  del /Q "%DEST%\FifineAmpliASIO.dll" "%DEST%\FifineAmpliPanel.exe" 2>nul
  rmdir "%DEST%" 2>nul
)
if exist "%DEST86%\FifineAmpliASIO.dll" (
  "%SystemRoot%\SysWOW64\regsvr32.exe" /u /s "%DEST86%\FifineAmpliASIO.dll"
  del /Q "%DEST86%\FifineAmpliASIO.dll" "%DEST86%\FifineAmpliPanel.exe" 2>nul
  rmdir "%DEST86%" 2>nul
)
del /Q "%ProgramData%\Microsoft\Windows\Start Menu\Programs\11asio Panel.lnk" 2>nul
del /Q "%ProgramData%\Microsoft\Windows\Start Menu\Programs\Fifine Ampli ASIO Panel.lnk" 2>nul
reg delete "HKCU\Software\FifineAmpliASIO" /f >nul 2>&1
echo Removed.
pause
