/**
  ******************************************************************************
  * @file    app_vcom.c
  * @brief   Virtual COM 回显：主循环取缓存 → CDC 回发
  ******************************************************************************
  * 数据通路：
  *   USB OUT 中断 → CDC_Receive_FS() → 接收环形缓存
  *   app_poll() → vcom_poll() → CDC_ReadRx() → CDC_Transmit_FS() → USB IN
  *
  * 为什么不在中断里直接回发：
  *   1) 中断里不能等待传输完成，业务逻辑放主循环更清晰；
  *   2) 后续要接协议解析时，主循环上下文才有足够栈与自由度。
  ******************************************************************************
  */

#include "app_vcom.h"

#include "usbd_cdc_if.h"

#include <string.h>

/* 发送缓冲必须是静态的：USBD_CDC_SetTxBuffer 保存的是指针，
 * 传输完成（IN 中断）之前缓冲区内容必须保持有效。 */
static uint8_t  s_tx_buf[VCOM_ECHO_CHUNK];

/* 上一次发送未完成时暂存的数据（USB 忙时不能丢） */
static uint8_t  s_pending[VCOM_ECHO_CHUNK];
static uint16_t s_pending_len;

static uint32_t s_echoed;
static uint32_t s_dropped;

void vcom_init(void)
{
  s_pending_len = 0U;
  s_echoed      = 0U;
  s_dropped     = 0U;
}

void vcom_poll(void)
{
  uint16_t n;

  /* 1) 先补发上一轮没发出去的数据 */
  if (s_pending_len > 0U)
  {
    if (CDC_Transmit_FS(s_pending, s_pending_len) == (uint8_t)USBD_OK)
    {
      s_echoed += s_pending_len;
      s_pending_len = 0U;
    }
    else
    {
      return;               /* 仍然忙，下一轮再试 */
    }
  }

  /* 2) 确认 IN 端点空闲后再填充发送缓冲。
   *    否则 CDC_ReadRx() 会改写上一次仍在传输中的数据（实测表现为
   *    "回显长度正确、内容随机"）。 */
  if (CDC_TxReady() == 0U)
  {
    return;
  }

  /* 3) 从接收缓存取新数据 */
  n = CDC_ReadRx(s_tx_buf, (uint16_t)sizeof(s_tx_buf));
  if (n == 0U)
  {
    return;
  }

  /* 4) 回发；忙则暂存 */
  if (CDC_Transmit_FS(s_tx_buf, n) == (uint8_t)USBD_OK)
  {
    s_echoed += n;
  }
  else
  {
    (void)memcpy(s_pending, s_tx_buf, n);
    s_pending_len = n;
  }
}

void vcom_get_stats(uint32_t *echoed, uint32_t *dropped)
{
  if (echoed != NULL)
  {
    *echoed = s_echoed;
  }
  if (dropped != NULL)
  {
    *dropped = s_dropped;
  }
}
