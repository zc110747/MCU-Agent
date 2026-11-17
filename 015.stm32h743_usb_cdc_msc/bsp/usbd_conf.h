/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : usbd_conf.h
  * @version        : v1.0_Cube
  * @brief          : Header for usbd_conf.c file.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __USBD_CONF__H__
#define __USBD_CONF__H__

#ifdef __cplusplus
 extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* 本工程没有 CubeMX 的 main.h：板级定义在 bsp.h 里 */
#include "bsp.h"
#include "stm32h7xx.h"
#include "stm32h7xx_hal.h"

/* USER CODE BEGIN INCLUDE */

/* USER CODE END INCLUDE */

/** @addtogroup USBD_OTG_DRIVER
  * @brief Driver for Usb device.
  * @{
  */

/** @defgroup USBD_CONF USBD_CONF
  * @brief Configuration file for Usb otg low level driver.
  * @{
  */

/** @defgroup USBD_CONF_Exported_Variables USBD_CONF_Exported_Variables
  * @brief Public variables.
  * @{
  */

/**
  * @}
  */

/** @defgroup USBD_CONF_Exported_Defines USBD_CONF_Exported_Defines
  * @brief Defines for configuration of the Usb device.
  * @{
  */

/*---------- -----------*/
/* 复合设备：MSC(接口 0) + CDC(接口 1 控制 / 接口 2 数据) = 3 个接口 */
#define USBD_MAX_NUM_INTERFACES     3U
/*---------- -----------*/
#define USBD_MAX_NUM_CONFIGURATION     1U
/*---------- -----------*/
#define USBD_MAX_STR_DESC_SIZ     512U
/*---------- -----------*/
#define USBD_DEBUG_LEVEL     0U
/*---------- -----------*/
#define USBD_LPM_ENABLED     0U   /* bcdUSB 2.00 + 无 BOS 描述符 */
/*---------- -----------*/
#define USBD_SELF_POWERED     1U
/*---------- -----------*/
#define MSC_MEDIA_PACKET     8192U

/*---------- 复合设备（USB Composite Device）配置 -----------*/
/* 启用 ST 库的复合类框架（usbd_core.c 里据此走 tclasslist[] 分支） */
#define USE_USBD_COMPOSITE
/* 同时激活的类数量与类内最大资源 */
#define USBD_MAX_SUPPORTED_CLASS     2U
#define USBD_MAX_CLASS_ENDPOINTS     3U
#define USBD_MAX_CLASS_INTERFACES    2U
/* 选择参与的类 */
#define USBD_CMPSIT_ACTIVATE_MSC     1U
#define USBD_CMPSIT_ACTIVATE_CDC     1U
/* CDC 由 2 个接口组成，必须带 IAD 才能让 Windows 正确绑定 usbser */
#define USBD_COMPOSITE_USE_IAD       1U
/* 配置描述符里的 iConfiguration 索引（0 = 无配置字符串） */
#define USBD_CONFIG_STR_DESC_IDX     0U
/* 配置描述符缓冲区大小（MSC 23B + CDC 67B + 配置头 9B，256 足够） */
#define USBD_CMPST_MAX_CONFDESC_SZ   256U

/* CDC 端点分配（必须与 usb_device.c 中传给 USBD_RegisterClassComposite 的
 * EpAddr 数组一致；composite 模式下实际地址由框架回填，这里只用于可读性） */
#define CDC_IN_EP                    0x82U   /* CDC 数据 IN  （EP2 IN）  */
#define CDC_OUT_EP                   0x02U   /* CDC 数据 OUT （EP2 OUT） */
#define CDC_CMD_EP                   0x83U   /* CDC 命令 IN  （EP3 IN）  */

/****************************************/
/* #define for FS and HS identification */
#define DEVICE_FS 		0
#define DEVICE_HS 		1

/**
  * @}
  */

/** @defgroup USBD_CONF_Exported_Macros USBD_CONF_Exported_Macros
  * @brief Aliases.
  * @{
  */
/* Memory management macros make sure to use static memory allocation */
/** Alias for memory allocation. */

#define USBD_malloc         (void *)USBD_static_malloc

/** Alias for memory release. */
#define USBD_free           USBD_static_free

/** Alias for memory set. */
#define USBD_memset         memset

/** Alias for memory copy. */
#define USBD_memcpy         memcpy

/** Alias for delay. */
#define USBD_Delay          HAL_Delay

/* DEBUG macros */

#if (USBD_DEBUG_LEVEL > 0)
#define USBD_UsrLog(...)    printf(__VA_ARGS__);\
                            printf("\n");
#else
#define USBD_UsrLog(...)
#endif /* (USBD_DEBUG_LEVEL > 0U) */

#if (USBD_DEBUG_LEVEL > 1)

#define USBD_ErrLog(...)    printf("ERROR: ");\
                            printf(__VA_ARGS__);\
                            printf("\n");
#else
#define USBD_ErrLog(...)
#endif /* (USBD_DEBUG_LEVEL > 1U) */

#if (USBD_DEBUG_LEVEL > 2)
#define USBD_DbgLog(...)    printf("DEBUG : ");\
                            printf(__VA_ARGS__);\
                            printf("\n");
#else
#define USBD_DbgLog(...)
#endif /* (USBD_DEBUG_LEVEL > 2U) */

/**
  * @}
  */

/** @defgroup USBD_CONF_Exported_Types USBD_CONF_Exported_Types
  * @brief Types.
  * @{
  */

/**
  * @}
  */

/** @defgroup USBD_CONF_Exported_FunctionsPrototype USBD_CONF_Exported_FunctionsPrototype
  * @brief Declaration of public functions for Usb device.
  * @{
  */

/* Exported functions -------------------------------------------------------*/
void *USBD_static_malloc(uint32_t size);
void USBD_static_free(void *p);

/**
  * @}
  */

/**
  * @}
  */

/**
  * @}
  */

#ifdef __cplusplus
}
#endif

#endif /* __USBD_CONF__H__ */

