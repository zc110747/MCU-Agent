@echo off
setlocal
set "ERR=0"

REM Resolve the project directory (strip the trailing backslash to avoid the
REM \" quoting bug when the path is passed to cmake).
set "SCRIPT_DIR=%~dp0"
if "%SCRIPT_DIR:~-1%"=="\" set "SCRIPT_DIR=%SCRIPT_DIR:~0,-1%"
cd /d "%SCRIPT_DIR%"

echo ============================================================
echo [Build] 103.stm32f429_zephyr - Zephyr web server (F429IGT6)
echo ============================================================

REM --- Step 1: required tools -------------------------------------------------
set "TOOLMISS=0"
for %%T in (cmake ninja arm-none-eabi-gcc) do (
    where %%T >nul 2>nul
    if errorlevel 1 (
        echo [ERROR] Required tool not found: %%T
        set "TOOLMISS=1"
    )
)
if not "%TOOLMISS%"=="0" (
    set "ERR=1"
    goto END
)

REM --- Step 2: a Python interpreter that can run Zephyr's build helpers ------
REM "python" on PATH is not necessarily the interpreter Zephyr was set up with
REM (editors and tool managers ship their own). Probe it, then fall back to the
REM Windows py launcher and pin the REAL executable path - the value is handed
REM to CMake as Python3_EXECUTABLE, so it has to be a path, not "py -3".
if not defined PYTHON3_EXECUTABLE set "PYTHON3_EXECUTABLE=python"
%PYTHON3_EXECUTABLE% -c "import pykwalify, yaml, elftools" >nul 2>nul
if errorlevel 1 (
    if /i "%PYTHON3_EXECUTABLE%"=="python" (
        for /f "delims=" %%P in ('py -3 -c "import sys; print(sys.executable)" 2^>nul') do set "PY3_FALLBACK=%%P"
    )
)
if defined PY3_FALLBACK (
    "%PY3_FALLBACK%" -c "import pykwalify, yaml, elftools" >nul 2>nul
    if not errorlevel 1 (
        set "PYTHON3_EXECUTABLE=%PY3_FALLBACK%"
        echo [INFO] "python" lacks Zephyr's build requirements - using the py launcher instead.
    )
)
%PYTHON3_EXECUTABLE% -c "import pykwalify, yaml, elftools" >nul 2>nul
if errorlevel 1 (
    echo [ERROR] "%PYTHON3_EXECUTABLE%" cannot import pykwalify / PyYAML / pyelftools.
    echo         Point PYTHON3_EXECUTABLE at a Python with Zephyr's build
    echo         requirements installed, then run this script again:
    echo             set PYTHON3_EXECUTABLE=D:\path\to\python.exe
    echo         Or install them:
    echo             %PYTHON3_EXECUTABLE% -m pip install -r zephyr\zephyr\scripts\requirements.txt
    set "ERR=1"
    goto END
)

REM --- Step 3: derive the GNU Arm toolchain root from PATH -------------------
set "ZEPHYR_TOOLCHAIN_VARIANT=gnuarmemb"
if not defined GNUARMEMB_TOOLCHAIN_PATH (
    for %%I in (arm-none-eabi-gcc) do set "ARM_GCC_PATH=%%~$PATH:I"
)
if defined ARM_GCC_PATH (
    for %%D in ("%ARM_GCC_PATH%\..") do set "GNUARMEMB_TOOLCHAIN_PATH=%%~fD"
)

REM --- Step 4: configure -----------------------------------------------------
echo [STEP] cmake configure (board stm32f429ig)...
cmake -B build -GNinja -DBOARD=stm32f429ig -DBOARD_ROOT="%SCRIPT_DIR%" -DPython3_EXECUTABLE="%PYTHON3_EXECUTABLE%"
if errorlevel 1 (
    echo [ERROR] cmake configure failed.
    set "ERR=1"
    goto END
)

REM --- Step 5: build ---------------------------------------------------------
echo [STEP] ninja build...
ninja -C build
if errorlevel 1 (
    echo [ERROR] ninja build failed.
    set "ERR=1"
    goto END
)

echo.
echo [INFO] Output: build\zephyr\zephyr.elf / zephyr.bin / zephyr.hex
echo [INFO] Flash : openocd -f openocd.cfg -c "program build/zephyr/zephyr.elf verify reset exit"

:END
echo.
if "%ERR%"=="0" (
    echo [DONE] Build succeeded.
) else (
    echo [DONE] Build FAILED - see the errors above.
)
echo.
pause
exit /b %ERR%
