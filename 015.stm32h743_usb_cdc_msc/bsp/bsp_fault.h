/**
 ******************************************************************************
 * @file    bsp_fault.h
 * @brief   Hardware fault capture (HardFault / MemManage / BusFault / UsageFault).
 *
 * The report only touches the CPU registers and USART1's data register - no
 * HAL, no interrupts, no allocation - so it works from any exception context,
 * including one where the log ring buffer can never be drained again.
 ******************************************************************************
 */

#ifndef __BSP_FAULT_H__
#define __BSP_FAULT_H__

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Dump the fault status registers and the stacked frame to USART1
 * @param  tag  fault name, e.g. "HARDFAULT"
 */
void bsp_fault_report(const char *tag);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_FAULT_H__ */
