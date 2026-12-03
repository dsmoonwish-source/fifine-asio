@echo off
rem Installs and registers the driver. Run as Administrator.
setlocal
cd /d "%~dp0\.."

net session >nul 2>&1
if errorlevel 1 (
  echo This script needs administrator rights.
  echo Right-click install.bat and choose "Run as administrator".
  pause
  exit /b 1
)

set "DEST=%ProgramFiles%\Fifine Ampli ASIO"
set "DEST86=%ProgramFiles(x86)%\Fifine Ampli ASIO"

if exist "dist\x64\FifineAmpliASIO.dll" (
  if not exist "%DEST%" mkdir "%DEST%"
  rem a loaded driver DLL is locked: close FL Studio first
  copy /Y "dist\x64\FifineAmpliASIO.dll" "%DEST%\" >nul || goto :locked
  copy /Y "dist\x64\FifineAmpliPanel.exe" "%DEST%\" >nul
  regsvr32 /s "%DEST%\FifineAmpliASIO.dll" || goto :regfail
  echo Installed 64-bit driver to "%DEST%"
) else (
  echo dist\x64 not found - run scripts\build.bat first.
  pause
  exit /b 1
)

if exist "dist\x86\FifineAmpliASIO.dll" (
  if not exist "%DEST86%" mkdir "%DEST86%"
  copy /Y "dist\x86\FifineAmpliASIO.dll" "%DEST86%\" >nul || goto :locked
  copy /Y "dist\x86\FifineAmpliPanel.exe" "%DEST86%\" >nul
  "%SystemRoot%\SysWOW64\regsvr32.exe" /s "%DEST86%\FifineAmpliASIO.dll" || goto :regfail
  echo Installed 32-bit driver to "%DEST86%"
)

rem Start-menu shortcut for the control panel (and drop the pre-rename one)
del /Q "%ProgramData%\Microsoft\Windows\Start Menu\Programs\Fifine Ampli ASIO Panel.lnk" 2>nul
powershell -NoProfile -Command "$s=(New-Object -ComObject WScript.Shell).CreateShortcut([Environment]::GetFolderPath('CommonPrograms')+'\11asio Panel.lnk'); $s.TargetPath='%DEST%\FifineAmpliPanel.exe'; $s.Save()" >nul 2>&1

echo.
echo Done. In FL Studio: Options ^> Audio settings ^> choose "11asio".
pause
exit /b 0

:locked
echo Could not overwrite the driver - close FL Studio / any DAW and try again.
pause
exit /b 1
:regfail
echo Registration failed.
pause
exit /b 1
