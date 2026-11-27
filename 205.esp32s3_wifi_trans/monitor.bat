@echo off
REM ============================================================
REM  Open the console on the native USB port (USB2, USB-Serial-JTAG).
REM
REM      monitor.bat            auto-detect the console port
REM      monitor.bat COM23      use an explicit port
REM
REM  This is the log/console channel.  The AT command channel is
REM  the CH343P port (USB1) and must NOT be opened here, or the
REM  terminal would compete with the host for the AT link.
REM  Exit with Ctrl+].
REM ============================================================
setlocal EnableExtensions
cd /d "%~dp0"

echo === monitor: esp32s3_wifi_trans console ===
echo.
call "%~dp0tools\run_task.bat" monitor %~1
set "RC=%ERRORLEVEL%"

echo.
if not "%BAT_NOPAUSE%"=="1" pause
endlocal & exit /b %RC%
