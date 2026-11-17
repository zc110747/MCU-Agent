/**
  ******************************************************************************
  * @file    usbd_cdc_if.h
  * @brief   Virtual COM Port 接口层：USB 接收 → 环形缓存 → 主循环取用
  ******************************************************************************
  * 数据流（本阶段为回环 echo）：
  *   USB OUT 中断 → CDC_Receive_FS() → 写入 s_rx_ring
  *   主循环 app_poll() → vcom_poll() → CDC_ReadRx() → CDC_Transmit_FS()
  ******************************************************************************
  */

#ifndef __USBD_CDC_IF_H__
#define __USBD_CDC_IF_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "usbd_cdc.h"

/* USB 单次接收缓冲（一次 OUT 传输的最大长度，FS 下等于 64） */
#define APP_RX_DATA_SIZE     64U
/* USB 发送缓冲（主循环回显用，可容纳多次合并） */
#define APP_TX_DATA_SIZE     1024U
/* 接收环形缓存（USB 中断写入，主循环读出）。
 * 512 B 会被突发冲爆：主机一次 write(2048) 会在几毫秒内连发 32 个 64 B 包，
 * 主循环来不及取就丢数据（实测 2048 B 单发只回 1983 B，1 KB 流也有失配）。 */
#define VCOM_RX_RING_SIZE    8192U

/** CDC 接口回调集合 */
extern USBD_CDC_ItfTypeDef USBD_Interface_fops_FS;

/**
  * @brief  通过 Virtual COM 发送数据（非阻塞）
  * @param  Buf 数据指针，Len 长度（<= APP_TX_DATA_SIZE）
  * @retval USBD_OK / USBD_BUSY / USBD_FAIL
  * @note   上一次发送未完成时返回 USBD_BUSY，调用方应保留数据稍后重试
  */
uint8_t CDC_Transmit_FS(uint8_t *Buf, uint16_t Len);

/**
  * @brief  查询 IN 端点是否空闲（上一笔发送已完成）
  * @retval 1 = 空闲可发；0 = 仍在传输或未就绪
  * @note   调用方在填充发送缓冲前应先确认空闲，否则会改写正在传输的数据
  */
uint8_t CDC_TxReady(void);

/**
  * @brief  从接收环形缓存取数据（主循环上下文）
  * @param  dst 目标缓冲，max_len 最多读取字节数
  * @retval 实际读到的字节数（0 表示无数据）
  */
uint16_t CDC_ReadRx(uint8_t *dst, uint16_t max_len);

/**
  * @brief  读取收发统计（供调试观察）
  * @param  rx 累计接收字节，tx 累计发送字节，ovf 累计丢弃（缓存满）字节
  */
void CDC_GetStats(uint32_t *rx, uint32_t *tx, uint32_t *ovf);

#ifdef __cplusplus
}
#endif

#endif /* __USBD_CDC_IF_H__ */
