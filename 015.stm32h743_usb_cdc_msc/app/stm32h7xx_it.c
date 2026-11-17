/**
 ******************************************************************************
 * @file    stm32h7xx_it.c
 * @brief   Interrupt handlers that are not owned by a driver.
 *
 * The fault vectors live in bsp/bsp_fault.c (they need the register-level
 * dumper), the USART1 TXE drain in bsp/bsp_log.c, the USB PCD handler here.
 ******************************************************************************
 */

#include "stm32h7xx_hal.h"

#include "bsp_log.h"

/* USB device controller handle, defined in bsp/usbd_conf.c */
extern PCD_HandleTypeDef hpcd_USB_OTG_FS;

/* ------------------------------------------------------------------------ */
void SVC_Handler(void)
{
}

void DebugMon_Handler(void)
{
}

void PendSV_Handler(void)
{
}

void SysTick_Handler(void)
{
    HAL_IncTick();
}

/**
 * @brief  Console UART interrupt - only the TXE drain is enabled
 */
void USART1_IRQHandler(void)
{
    log_uart_tx_irq();
}

/**
 * @brief  USB OTG_FS interrupt - all device events go through the PCD driver
 */
void OTG_FS_IRQHandler(void)
{
    HAL_PCD_IRQHandler(&hpcd_USB_OTG_FS);
}
