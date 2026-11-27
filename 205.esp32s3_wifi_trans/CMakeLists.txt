# ---------------------------------------------------------------------------
# ESP32-S3 serial-to-WiFi module (AT command firmware)
#
# The board exposes two USB ports:
#   USB1 -> CH343P -> UART0 (GPIO43/44)  : the AT command / data channel
#   USB2 -> native USB-OTG (GPIO19/20)   : console + logs (USB-Serial-JTAG)
# UART0 therefore belongs to the module, not to the console.
# ---------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.16)

# Pin the version explicitly: this project lives inside a larger repository and
# idf.py would otherwise report a version derived from an unrelated tag.
set(PROJECT_VER "0.1.0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32s3_wifi_trans)
