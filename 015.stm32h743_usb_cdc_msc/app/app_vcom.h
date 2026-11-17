/**
  ******************************************************************************
  * @file    app_vcom.h
  * @brief   Virtual COM 应用层：主循环从接收缓存取数据并回发
  ******************************************************************************
  */

#ifndef __APP_VCOM_H__
#define __APP_VCOM_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/** 单次回显的最大字节数。
 * 取 1 KB 而不是 64 B：CDC IN 传输由 HAL 自动分包，一次提交大块能显著减少
 * 主循环轮次与 TxState 轮询开销；128 B 时 1 KB 流实测会因来不及排空而失配。 */
#define VCOM_ECHO_CHUNK   1024U

/**
  * @brief  初始化 Virtual COM 应用层（在 MX_USB_DEVICE_Init 之后调用）
  */
void vcom_init(void);

/**
  * @brief  主循环轮询：从接收缓存取数据并经 Virtual COM 回发
  * @note   必须在主循环里周期调用；上一次发送未完成时本轮直接返回，
  *         未发完的数据留到下一轮，不阻塞主循环。
  */
void vcom_poll(void);

/**
  * @brief  读取回显统计（调试用）
  * @param  echoed 已成功回发的字节数，dropped 因总线忙而丢弃的字节数
  */
void vcom_get_stats(uint32_t *echoed, uint32_t *dropped);

#ifdef __cplusplus
}
#endif

#endif /* __APP_VCOM_H__ */
