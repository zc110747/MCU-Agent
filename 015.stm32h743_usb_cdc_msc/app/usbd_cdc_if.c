/**
  ******************************************************************************
  * @file    usbd_cdc_if.c
  * @brief   Virtual COM Port 接口层实现（复合设备中的 CDC 类）
  ******************************************************************************
  * 关键点：
  *  - USB 回调运行在中断上下文，接收数据只做"拷进环形缓存 + 重新 arm 接收"，
  *    不做任何阻塞动作；
  *  - 主循环通过 CDC_ReadRx() 取走数据，再用 CDC_Transmit_FS() 回发；
  *  - 复合模式下每个类都有自己的 pClassDataCmsit[classId]，发送前必须把
  *    classId 指向 CDC 实例，否则会取到 MSC 的句柄。
  ******************************************************************************
  */

#include "usbd_cdc_if.h"

#include "usbd_composite_builder.h"

#include <string.h>

/* USB 收发缓冲 */
static uint8_t UserRxBufferFS[APP_RX_DATA_SIZE];
static uint8_t UserTxBufferFS[APP_TX_DATA_SIZE];

/* 接收环形缓存：head 由 USB 中断推进，tail 由主循环推进 */
static uint8_t           s_rx_ring[VCOM_RX_RING_SIZE];
static volatile uint16_t s_rx_head;
static volatile uint16_t s_rx_tail;

/* 统计量（调试观察用，可用 SWD 直接读） */
static volatile uint32_t s_rx_bytes;
static volatile uint32_t s_tx_bytes;
static volatile uint32_t s_rx_overflow;
static volatile uint8_t  s_dtr;          /* 主机是否拉起 DTR（打开串口） */

static int8_t CDC_Init_FS(void);
static int8_t CDC_DeInit_FS(void);
static int8_t CDC_Control_FS(uint8_t cmd, uint8_t *pbuf, uint16_t length);
static int8_t CDC_Receive_FS(uint8_t *pbuf, uint32_t *Len);
static int8_t CDC_TransmitCplt_FS(uint8_t *pbuf, uint32_t *Len, uint8_t epnum);

/* CDC 在本复合设备中的 classId，Init 时确定，中断上下文直接复用 */
static uint8_t s_cdc_id = 0xFFU;

USBD_CDC_ItfTypeDef USBD_Interface_fops_FS =
{
  CDC_Init_FS,
  CDC_DeInit_FS,
  CDC_Control_FS,
  CDC_Receive_FS,
  CDC_TransmitCplt_FS
};

extern USBD_HandleTypeDef hUsbDeviceFS;

/**
  * @brief  取 CDC 实例的 classId（找不到返回 0xFF）
  * @note   复合模式下 CDC 的 API 通过 ClassId 显式寻址，不必改动
  *         pdev->classId 这个全局游标，因此中断与主循环不会互相踩。
  */
static uint32_t cdc_class_id(void)
{
  return USBD_CMPSIT_GetClassID(&hUsbDeviceFS, CLASS_TYPE_CDC, 0U);
}

/**
  * @brief  取 CDC 实例的类句柄
  */
static USBD_CDC_HandleTypeDef *cdc_handle(uint32_t id)
{
  if (id >= USBD_MAX_SUPPORTED_CLASS)
  {
    return NULL;
  }
  return (USBD_CDC_HandleTypeDef *)hUsbDeviceFS.pClassDataCmsit[id];
}

/**
  * @brief  以 CDC 的 classId 重新挂接 OUT 接收
  * @note   复合模式下 USBD_CDC_SetRxBuffer() / USBD_CDC_ReceivePacket() 没有
  *         ClassId 形参，内部一律读 pdev->classId 这个**全局游标**：
  *           - hcdc = pClassDataCmsit[pdev->classId]
  *           - CDCOutEpAdd = USBD_CoreGetEPAdd(..., pdev->classId)
  *         USB 中断一次会顺序处理多个端点。若同一次中断里先处理了 MSC
  *         （游标被置为 MSC 的 classId），随后才进 CDC 的 OUT 回调，就会
  *         把 CDC 的接收缓冲写进 MSC 句柄、并把接收准备到 MSC 的 OUT 端点，
  *         最后 PCD 拿一个野指针当地址收数据 → MemManage / HardFault。
  *         实测：U 盘写文件的同时高速收发串口，几百毫秒内整机 HardFault
  *         （MMFAR = MSC 句柄里的垃圾值）。
  *         这里临时把游标切到 CDC，调用完立即恢复，临界区内关中断。
  */
static void cdc_arm_rx(uint8_t id, uint8_t *buf)
{
  uint32_t primask = __get_PRIMASK();
  uint32_t saved   = hUsbDeviceFS.classId;

  __disable_irq();
  hUsbDeviceFS.classId = id;
  (void)USBD_CDC_SetRxBuffer(&hUsbDeviceFS, buf);
  (void)USBD_CDC_ReceivePacket(&hUsbDeviceFS);
  hUsbDeviceFS.classId = saved;
  __set_PRIMASK(primask);
}

/*---------------------------------------------------------------------------*/
/* CDC 类回调                                                                */
/*---------------------------------------------------------------------------*/

static int8_t CDC_Init_FS(void)
{
  uint32_t id;

  s_rx_head     = 0U;
  s_rx_tail     = 0U;
  s_rx_bytes    = 0U;
  s_tx_bytes    = 0U;
  s_rx_overflow = 0U;

  id = cdc_class_id();
  if (id >= USBD_MAX_SUPPORTED_CLASS)
  {
    return (int8_t)USBD_FAIL;
  }
  s_cdc_id = (uint8_t)id;

  (void)USBD_CDC_SetTxBuffer(&hUsbDeviceFS, UserTxBufferFS, 0U, (uint8_t)id);
  cdc_arm_rx((uint8_t)id, UserRxBufferFS);

  return (int8_t)USBD_OK;
}

static int8_t CDC_DeInit_FS(void)
{
  return (int8_t)USBD_OK;
}

static int8_t CDC_Control_FS(uint8_t cmd, uint8_t *pbuf, uint16_t length)
{
  (void)length;

  switch (cmd)
  {
    case CDC_SET_LINE_CODING:
      /* 波特率/校验等仅记录用，VCOM 实际速率由 USB 决定，不做转换 */
      break;

    case CDC_GET_LINE_CODING:
      /* 返回 115200-8-N-1，主机据此显示 */
      if (pbuf != NULL)
      {
        pbuf[0] = 0x00U;
        pbuf[1] = 0xC2U;
        pbuf[2] = 0x01U;
        pbuf[3] = 0x00U;   /* 1 stop bit */
        pbuf[4] = 0x00U;   /* no parity  */
        pbuf[5] = 0x08U;   /* 8 data bits */
        pbuf[6] = 0x00U;
      }
      break;

    case CDC_SET_CONTROL_LINE_STATE:
      /* 主机拉起 DTR 表示串口已打开。CDC 类回调未透传 wValue，
       * 这里仅记录"已收到该请求"，供调试时判断主机是否已连接终端。 */
      s_dtr = 1U;
      break;

    case CDC_SEND_BREAK:
    default:
      break;
  }

  return (int8_t)USBD_OK;
}

/**
  * @brief  USB OUT 完成回调（中断上下文）
  * @note   只把数据搬进环形缓存并重新 arm 接收；缓存满则丢弃并计数
  */
static int8_t CDC_Receive_FS(uint8_t *pbuf, uint32_t *Len)
{
  uint32_t i;
  uint32_t len = (Len != NULL) ? *Len : 0U;

  for (i = 0U; i < len; i++)
  {
    uint16_t next = (uint16_t)((s_rx_head + 1U) % VCOM_RX_RING_SIZE);

    if (next == s_rx_tail)
    {
      /* 缓存满：丢弃剩余字节，避免覆盖未读数据 */
      s_rx_overflow += (len - i);
      break;
    }
    s_rx_ring[s_rx_head] = pbuf[i];
    s_rx_head = next;
    s_rx_bytes++;
  }

  if (s_cdc_id < USBD_MAX_SUPPORTED_CLASS)
  {
    cdc_arm_rx(s_cdc_id, pbuf);
  }

  return (int8_t)USBD_OK;
}

static int8_t CDC_TransmitCplt_FS(uint8_t *pbuf, uint32_t *Len, uint8_t epnum)
{
  (void)pbuf;
  (void)Len;
  (void)epnum;
  return (int8_t)USBD_OK;
}

/*---------------------------------------------------------------------------*/
/* 对外 API                                                                  */
/*---------------------------------------------------------------------------*/

uint8_t CDC_Transmit_FS(uint8_t *Buf, uint16_t Len)
{
  USBD_CDC_HandleTypeDef *hcdc;
  uint32_t id;

  if ((Buf == NULL) || (Len == 0U))
  {
    return (uint8_t)USBD_FAIL;
  }

  id = cdc_class_id();
  if (id >= USBD_MAX_SUPPORTED_CLASS)
  {
    return (uint8_t)USBD_FAIL;
  }

  hcdc = cdc_handle(id);
  if (hcdc == NULL)
  {
    return (uint8_t)USBD_FAIL;
  }
  if (hcdc->TxState != 0U)
  {
    return (uint8_t)USBD_BUSY;
  }

  (void)USBD_CDC_SetTxBuffer(&hUsbDeviceFS, Buf, Len, (uint8_t)id);
  if (USBD_CDC_TransmitPacket(&hUsbDeviceFS, (uint8_t)id) != (uint8_t)USBD_OK)
  {
    return (uint8_t)USBD_FAIL;
  }

  s_tx_bytes += Len;
  return (uint8_t)USBD_OK;
}

uint8_t CDC_TxReady(void)
{
  USBD_CDC_HandleTypeDef *hcdc;
  uint32_t id = cdc_class_id();

  if (id >= USBD_MAX_SUPPORTED_CLASS)
  {
    return 0U;
  }
  hcdc = cdc_handle(id);
  if (hcdc == NULL)
  {
    return 0U;
  }
  return (hcdc->TxState == 0U) ? 1U : 0U;
}

uint16_t CDC_ReadRx(uint8_t *dst, uint16_t max_len)
{
  uint16_t n = 0U;

  if ((dst == NULL) || (max_len == 0U))
  {
    return 0U;
  }

  while ((n < max_len) && (s_rx_tail != s_rx_head))
  {
    dst[n] = s_rx_ring[s_rx_tail];
    s_rx_tail = (uint16_t)((s_rx_tail + 1U) % VCOM_RX_RING_SIZE);
    n++;
  }

  return n;
}

void CDC_GetStats(uint32_t *rx, uint32_t *tx, uint32_t *ovf)
{
  if (rx != NULL)
  {
    *rx = s_rx_bytes;
  }
  if (tx != NULL)
  {
    *tx = s_tx_bytes;
  }
  if (ovf != NULL)
  {
    *ovf = s_rx_overflow;
  }
}
