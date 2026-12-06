@echo off
rem Drag one or more Sega Genesis / Mega Drive cartridge ROMs (.bin/.md/.gen/.smd)
rem onto this file to build native Windows ports.
rem Output: <engine>\.local\ports\<game-name>\Play.bat
rem (No parenthesised IF blocks below: ROM names like "Game (USA).bin" would break them.)
setlocal
rem SHIFT also shifts %0, so remember this folder before the loop.
set "HERE=%~dp0"
if not "%~1"=="" goto check_python
echo Drag a Genesis ROM file (.bin .md .gen .smd) onto this batch file to recompile it.
echo.
pause
exit /b 1

:check_python
where python >nul 2>nul
if not errorlevel 1 goto start
echo Python 3 was not found on PATH.
pause
exit /b 1

:start
set FAILED=0
:next
if "%~1"=="" goto done
echo.
echo ================================================================
echo  Recompiling: "%~nx1"
echo ================================================================
python "%HERE%genesis_dragdrop.py" recompile "%~f1"
if not errorlevel 1 goto ok
echo *** FAILED: "%~nx1"
set FAILED=1
:ok
shift
goto next

:done
echo.
if "%FAILED%"=="1" goto failed
echo All done. Ports are in "%HERE%..\.local\ports"
echo Open a port folder and double-click Play.bat
pause
exit /b 0

:failed
echo Finished with errors - see messages above.
pause
exit /b 1
