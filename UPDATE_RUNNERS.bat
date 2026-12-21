@echo off
setlocal EnableExtensions EnableDelayedExpansion
rem Incrementally rebuilds the shared runner inside every Genesis port under
rem .local\ports.  Each port's b\ tree compiles the engine's runner\ sources
rem directly from this repo, so this recompiles only what changed - no wipe,
rem no full rebuild, and each port's settings, saves and states are preserved.
rem (Unlike BUILD_PORTS.bat --force, which REPLACES ports and loses their saves.)
rem
rem Usage:  UPDATE_RUNNERS.bat [jobs] [nopause]
rem   jobs    parallel compile jobs per port (default: CPU count, capped at 16)
rem   nopause do not pause at the end (for running from a terminal/agent)

set "HERE=%~dp0"
set "PORTS=%HERE%.local\ports"
set "JOBS=%NUMBER_OF_PROCESSORS%"
set "NOPAUSE="

:argloop
if "%~1"=="" goto argsdone
if /i "%~1"=="nopause" (set "NOPAUSE=1") else (set "JOBS=%~1")
shift
goto argloop
:argsdone

rem Validate/normalize the job count.
echo %JOBS%|findstr /r "^[1-9][0-9]*$" >nul || set "JOBS=%NUMBER_OF_PROCESSORS%"
if %JOBS% GTR 16 set "JOBS=16"

where cmake >nul 2>nul || (echo CMake was not found on PATH.& exit /b 1)
where ninja >nul 2>nul || (echo Ninja was not found on PATH.& exit /b 1)
if not exist "%PORTS%\" (echo No ports folder at %PORTS%.& exit /b 1)

echo Updating runners for ports in %PORTS%
echo   %JOBS% parallel job(s) per port; output is appended to each port's build.log
echo.

set "BUILT=0"
set "FAILEDLIST="
set "FAILURES=0"
set "SKIPPED=0"

for /d %%D in ("%PORTS%\*") do (
    if exist "%%~fD\b\CMakeCache.txt" (
        set /a BUILT+=1
        echo [!BUILT!] %%~nxD
        >>"%%~fD\build.log" echo.
        >>"%%~fD\build.log" echo == UPDATE_RUNNERS.bat incremental runner rebuild %DATE% %TIME%
        cmake --build "%%~fD\b" --config Release --parallel %JOBS% >>"%%~fD\build.log" 2>&1
        if errorlevel 1 (
            set /a FAILURES+=1
            set "FAILEDLIST=!FAILEDLIST! %%~nxD"
            echo     FAILED - see %%~fD\build.log
        ) else (
            echo     ok
        )
    ) else (
        set /a SKIPPED+=1
        echo [skip] %%~nxD ^(no b\ build tree - not built yet^)
    )
)

echo.
echo Finished: !BUILT! port(s) built, !SKIPPED! skipped, !FAILURES! failed.
if defined FAILEDLIST echo Failed ports:!FAILEDLIST!
if not defined NOPAUSE pause
if defined FAILEDLIST exit /b 1
exit /b 0