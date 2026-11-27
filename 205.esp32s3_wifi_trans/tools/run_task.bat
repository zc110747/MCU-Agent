@echo off
REM ============================================================
REM  INTERNAL helper used by build.bat / flash.bat / monitor.bat
REM      tools\run_task.bat <task> [arg...]
REM  Activates the toolchain, runs tools\idf_task.py and mirrors
REM  the whole output (stdout+stderr, ANSI stripped) into
REM  build_log.txt so a failure can be read back afterwards.
REM ============================================================
setlocal
chcp 65001 >nul 2>&1
call "%~dp0idf_env.bat"

set "PROJ=%~dp0.."
cd /d "%PROJ%"
set "LOG=%PROJ%\build_log.txt"

echo === idf_task.py %* === > "%LOG%"
"%IDF_PYTHON_ENV_PATH%\Scripts\python.exe" "%~dp0idf_task.py" %* >> "%LOG%" 2>&1
set "RC=%ERRORLEVEL%"
echo. >> "%LOG%"
echo === EXIT CODE %RC% === >> "%LOG%"

"%IDF_PYTHON_ENV_PATH%\Scripts\python.exe" "%~dp0strip_ansi.py" "%LOG%"

endlocal & exit /b %RC%
