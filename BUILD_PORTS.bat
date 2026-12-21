@echo off
rem Builds a port for every Genesis / Mega Drive cartridge ROM in E:\games\recomp\_ROMS\SEGA, several at
rem once (as many as the CPU count and free memory allow). Ports go to .local\ports\<name>\, one log per
rem port in .local\build_ports\. Ports already built are skipped (a rebuild would REPLACE the port and
rem its saves), so it can be run again after a stop.
rem Options pass through, e.g.:  BUILD_PORTS.bat --dry-run   --workers 2   --min-free 4   -- --no-refine
setlocal
set "HERE=%~dp0"
where python >nul 2>nul
if not errorlevel 1 goto run
echo Python 3 was not found on PATH.
pause
exit /b 1

:run
python "%HERE%tools\build_ports.py" --roms "E:\games\recomp\_ROMS\SEGA" %*
set RESULT=%ERRORLEVEL%
echo.
pause
exit /b %RESULT%
