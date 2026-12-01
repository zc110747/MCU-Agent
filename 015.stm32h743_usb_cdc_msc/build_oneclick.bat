@echo off
REM ============================================================
REM  One-click build script
REM  Project : 015.stm32h743_usb_cdc_msc
REM  Type    : STM32 CMake preset (arm-none-eabi-gcc + Ninja)
REM  Flow    : configure -> clean -> build -> (optional) flash
REM  Usage   : build_oneclick.bat            build only
REM            build_oneclick.bat flash      build, then flash via ST-Link
REM  Notes   : English output only; every exit pauses.
REM ============================================================
setlocal
set "ERR=0"
cd /d "%~dp0"

echo ============================================================
echo [Build] 015.stm32h743_usb_cdc_msc
echo ============================================================

REM --- Step 1: required tools ---
set "TOOLMISS=0"
for %%T in (cmake ninja arm-none-eabi-gcc) do (
    where %%T >nul 2>&1
    if errorlevel 1 (
        echo [ERROR] Required tool not found: %%T
        set "TOOLMISS=1"
    )
)
if not "%TOOLMISS%"=="0" (
    echo         Install the toolchain and make sure it is on PATH.
    set "ERR=1"
    goto END
)

REM --- Step 2: required source trees (kept out of git on purpose) ---
if not exist "Drivers" (
    echo [ERROR] Drivers directory not found in project root.
    echo         Copy ..\support_tools\env_support_for_stm32h743\Drivers into this folder.
    set "ERR=1"
    goto END
)
if not exist "third_party\FatFs" (
    echo [ERROR] third_party\FatFs not found.
    echo         Copy ..\support_tools\env_support_for_stm32h743\third_party into this folder.
    set "ERR=1"
    goto END
)
if not exist "third_party\STM32_USB_Device_Library\Core\Src\usbd_core.c" (
    echo [ERROR] third_party\STM32_USB_Device_Library not found.
    echo         Copy ST's USB device library into third_party, see README section 4.
    set "ERR=1"
    goto END
)

REM --- Step 3: build ---
echo [STEP] Configure (cmake --preset debug)...
cmake --preset debug
if errorlevel 1 (
    echo [ERROR] Configure failed.
    set "ERR=1"
    goto END
)

echo [STEP] Clean...
cmake --build build/debug --target clean
if errorlevel 1 (
    echo [ERROR] Clean failed.
    set "ERR=1"
    goto END
)

echo [STEP] Build...
cmake --build build/debug
if errorlevel 1 (
    echo [ERROR] Build failed.
    set "ERR=1"
    goto END
)

REM --- Step 4: optional flash ---
if /i "%1"=="flash" goto FLASH
goto DONE

:FLASH
echo [STEP] Flash (OpenOCD + ST-Link)...
where openocd >nul 2>&1
if errorlevel 1 (
    echo [ERROR] openocd not found on PATH.
    set "ERR=1"
    goto END
)
openocd -f openocd.cfg -c "program build/debug/h743_usb_cdc_msc.elf verify reset exit"
if errorlevel 1 (
    echo [ERROR] Flash failed.
    set "ERR=1"
    goto END
)

:DONE
echo.
if %ERR%==0 ( echo [DONE] Build succeeded. ) else ( echo [DONE] Build FAILED - see errors above. )
:END
pause
exit /b %ERR%
