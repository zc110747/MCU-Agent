cmake_minimum_required(VERSION 3.20)

project(h743_usb_cdc_msc
        VERSION 1.0.0
        LANGUAGES C ASM)

# ---------------------------------------------------------------------------
# Dependencies (all local: no network, no CubeMX / CubeIDE / Keil / IAR)
# ---------------------------------------------------------------------------
set(THIRD_PARTY  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
set(DRIVERS_DIR  ${CMAKE_CURRENT_SOURCE_DIR}/Drivers)
set(HAL_DIR      ${DRIVERS_DIR}/STM32H7xx_HAL_Driver)
set(CMSIS_CORE   ${DRIVERS_DIR}/CMSIS/Core/Include)
set(CMSIS_DEVICE sys_startup)                     # local startup/device headers/linker

set(FATFS_DIR    ${THIRD_PARTY}/FatFs)
set(USB_LIB      ${THIRD_PARTY}/STM32_USB_Device_Library)

foreach(_d ${FATFS_DIR} ${USB_LIB} ${CMSIS_CORE} ${CMSIS_DEVICE} ${HAL_DIR})
  if(NOT EXISTS ${_d})
    message(FATAL_ERROR "Missing dependency: ${_d}")
  endif()
endforeach()

set(TARGET ${PROJECT_NAME})

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
set(APP_SOURCES
  app/main.c
  app/app_main.c
  app/app_storage.c
  app/app_vcom.c
  app/stm32h7xx_it.c
  app/usb_device.c
  app/usbd_desc.c
  app/usbd_cdc_if.c
  app/usbd_storage_if.c
)

set(BSP_SOURCES
  bsp/bsp.c
  bsp/bsp_led.c
  bsp/bsp_log.c
  bsp/bsp_usart.c
  bsp/bsp_sdcard.c
  bsp/bsp_fault.c
  bsp/diskio.c
  bsp/usbd_conf.c
  app/syscalls.c
  ${CMSIS_DEVICE}/system_stm32h7xx.c
  ${CMSIS_DEVICE}/gcc/startup_stm32h743xx.s
)

# Only the HAL modules this project actually uses.
set(HAL_SOURCES
  ${HAL_DIR}/Src/stm32h7xx_hal.c
  ${HAL_DIR}/Src/stm32h7xx_hal_cortex.c
  ${HAL_DIR}/Src/stm32h7xx_hal_rcc.c
  ${HAL_DIR}/Src/stm32h7xx_hal_rcc_ex.c
  ${HAL_DIR}/Src/stm32h7xx_hal_gpio.c
  ${HAL_DIR}/Src/stm32h7xx_hal_pwr.c
  ${HAL_DIR}/Src/stm32h7xx_hal_pwr_ex.c
  ${HAL_DIR}/Src/stm32h7xx_hal_dma.c
  ${HAL_DIR}/Src/stm32h7xx_hal_dma_ex.c
  ${HAL_DIR}/Src/stm32h7xx_hal_uart.c
  ${HAL_DIR}/Src/stm32h7xx_hal_uart_ex.c
  ${HAL_DIR}/Src/stm32h7xx_hal_pcd.c
  ${HAL_DIR}/Src/stm32h7xx_hal_pcd_ex.c
  ${HAL_DIR}/Src/stm32h7xx_hal_sd.c
  ${HAL_DIR}/Src/stm32h7xx_hal_flash.c
  ${HAL_DIR}/Src/stm32h7xx_hal_flash_ex.c
  ${HAL_DIR}/Src/stm32h7xx_ll_usb.c
  ${HAL_DIR}/Src/stm32h7xx_ll_sdmmc.c
)

set(FATFS_SOURCES
  ${FATFS_DIR}/ff.c
  ${FATFS_DIR}/ffunicode.c
  ${FATFS_DIR}/ffsystem.c
)

set(USB_SOURCES
  ${USB_LIB}/Core/Src/usbd_core.c
  ${USB_LIB}/Core/Src/usbd_ctlreq.c
  ${USB_LIB}/Core/Src/usbd_ioreq.c
  ${USB_LIB}/Class/CDC/Src/usbd_cdc.c
  ${USB_LIB}/Class/MSC/Src/usbd_msc.c
  ${USB_LIB}/Class/MSC/Src/usbd_msc_bot.c
  ${USB_LIB}/Class/MSC/Src/usbd_msc_data.c
  ${USB_LIB}/Class/MSC/Src/usbd_msc_scsi.c
  ${USB_LIB}/Class/CompositeBuilder/Src/usbd_composite_builder.c
)

add_executable(${TARGET}
  ${APP_SOURCES} ${BSP_SOURCES} ${HAL_SOURCES} ${FATFS_SOURCES} ${USB_SOURCES})

target_include_directories(${TARGET} PRIVATE
  app
  bsp
  ${CMSIS_CORE}
  ${CMSIS_DEVICE}
  ${HAL_DIR}/Inc
  ${FATFS_DIR}
  ${USB_LIB}/Core/Inc
  ${USB_LIB}/Class/CDC/Inc
  ${USB_LIB}/Class/MSC/Inc
  ${USB_LIB}/Class/CompositeBuilder/Inc
)

target_compile_definitions(${TARGET} PRIVATE
  STM32H743xx
  USE_HAL_DRIVER
)

target_compile_options(${TARGET} PRIVATE
  -Wall -Wextra
  -Wno-unused-parameter
  -Wdouble-promotion
  -Wshadow
  -ffunction-sections
  -fdata-sections
  -fno-common
  -fstack-usage
  $<$<CONFIG:Debug>:-Og>
  $<$<CONFIG:Debug>:-g3>
  $<$<CONFIG:Debug>:-gdwarf-4>
  $<$<CONFIG:Release>:-Os>
  $<$<CONFIG:Release>:-g>
)

# The ST HAL, the ST USB device library and FatFs are third-party trees: their
# warnings are not actionable here, and keeping -w on them is what makes
# "zero warnings" a meaningful statement about *this* code base.
set_source_files_properties(${HAL_SOURCES} ${USB_SOURCES} ${FATFS_SOURCES}
  PROPERTIES COMPILE_OPTIONS "-w")

set(LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/sys_startup/stm32h743zi_flash.ld)

target_link_options(${TARGET} PRIVATE
  -T${LINKER_SCRIPT}
  --specs=nano.specs
  --specs=nosys.specs
  -Wl,--gc-sections
  -Wl,--no-warn-rwx-segments
  -Wl,--print-memory-usage
  -Wl,-Map=${TARGET}.map,--cref
)
set_target_properties(${TARGET} PROPERTIES
  SUFFIX ".elf"
  LINK_DEPENDS ${LINKER_SCRIPT})

add_custom_command(TARGET ${TARGET} POST_BUILD
  COMMAND ${CMAKE_OBJCOPY} -O ihex   $<TARGET_FILE:${TARGET}> ${TARGET}.hex
  COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${TARGET}> ${TARGET}.bin
  COMMAND ${CMAKE_SIZE} $<TARGET_FILE:${TARGET}>
  COMMENT "Generating .hex/.bin and size report")

# ---------------------------------------------------------------------------
# Convenience targets: flash / erase / reset via OpenOCD + ST-Link
# ---------------------------------------------------------------------------
find_program(OPENOCD_EXE openocd)
if(OPENOCD_EXE)
  set(OOCD_CFG ${CMAKE_CURRENT_SOURCE_DIR}/openocd.cfg)
  add_custom_target(flash
    COMMAND ${OPENOCD_EXE} -f ${OOCD_CFG}
            -c "program $<TARGET_FILE:${TARGET}> verify reset exit"
    DEPENDS ${TARGET}
    COMMENT "Flashing via ST-Link")
  add_custom_target(erase
    COMMAND ${OPENOCD_EXE} -f ${OOCD_CFG}
            -c "init" -c "reset halt" -c "stm32h7x mass_erase 0" -c "exit"
    COMMENT "Mass erasing flash bank 0")
  add_custom_target(reset
    COMMAND ${OPENOCD_EXE} -f ${OOCD_CFG} -c "init" -c "reset run" -c "exit"
    COMMENT "Resetting target")
else()
  message(STATUS "openocd not found in PATH - flash/erase/reset targets disabled")
endif()
