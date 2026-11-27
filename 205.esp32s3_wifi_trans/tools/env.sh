#!/usr/bin/env bash
# ESP-IDF environment for Git Bash (mirror of tools/idf_env.bat).
#   Usage:  source tools/env.sh
#
# Path style matters here: PATH entries are written MSYS-style (/c/...) because
# Git Bash re-writes the variable when it hands it to a native child process,
# and a "C:/..." entry comes out as "/Espressif/..." -- the toolchain then
# exists but is invisible, and cmake reports "not a full path and was not found
# in the PATH" while the exact same path works on the command line.
# The IDF_* variables stay in Windows form because idf.py and CMake use them
# verbatim.

export IDF_TOOLS_PATH="${IDF_TOOLS_PATH:-C:/Espressif/tools}"
export IDF_PATH="${IDF_PATH:-D:/data/agent-tools/esp32/v6.1/esp-idf}"
export IDF_PYTHON_ENV_PATH="${IDF_PYTHON_ENV_PATH:-C:/Espressif/tools/python/v6.1/venv}"
export ESP_ROM_ELF_DIR="${ESP_ROM_ELF_DIR:-C:/Espressif/tools/esp-rom-elfs/20241011/}"
export IDF_COMPONENT_STORAGE_URL="${IDF_COMPONENT_STORAGE_URL:-file://C:/Espressif/tools}"
export IDF_COMPONENT_LOCAL_STORAGE_URL="${IDF_COMPONENT_LOCAL_STORAGE_URL:-file://C:/Espressif/tools}"
export IDF_CCACHE_ENABLE=1
export PYTHONUTF8=1

TC="/c/Espressif/tools"

# MSYSTEM makes idf.py take a POSIX branch that cannot find the toolchain.
unset MSYSTEM

export PATH="$TC/python/v6.1/venv/Scripts:$TC/xtensa-esp-elf/esp-15.2.0_20251204/xtensa-esp-elf/bin:$TC/esp32ulp-elf/2.38_20240113/esp32ulp-elf/bin:$TC/cmake/4.0.3/bin:$TC/ninja/1.12.1:$TC/ccache/4.12.1/ccache-4.12.1-windows-x86_64:$IDF_PATH/tools:$PATH"

export ESP_IDF_VERSION="${ESP_IDF_VERSION:-6.1.0}"
export PY="$TC/python/v6.1/venv/Scripts/python.exe"
