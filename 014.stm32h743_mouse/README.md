# 014 · OV5640 运动感应 USB HID 鼠标（STM32H743ZIT6）

> 把 OV5640 摄像头变成一只**免驱 USB 鼠标**：DCMI 连续采集 400×300 YUV422，裁剪到 160×120 后做
> SAD 块匹配求运动向量，经运动滤波 → 鼠标累加器 → 标准 4 字节 HID 报告发给主机。物理按键提供左/中/右键与滚轮，
> UART 另有一套 AT 风格的调试命令（`STATUS` / `MOVE` / `WHEEL` / `PAN` / `BUTTON` / `CLICK` / `RELEASE`），
> 方便在没有主机的时候注入输入、读回状态。

工程分层刻意做得很干净：`app/main.c` **只负责调度**（何时跑），不碰任何外设寄存器；业务逻辑分别在
`algorithms/`（SAD 匹配 + 滤波）、`mouse/`（输入合并、累加器、按键边沿队列、报告生成）、
`protocol/`（UART 帧与命令）、`usb/`（描述符与 HID 端点）、`bsp/`（时钟/引脚/DMA/按键消抖）。

## 硬件与关键参数

| 项 | 值 | 来源 / 备注 |
|---|---|---|
| MCU | STM32H743ZIT6，Cortex-M7 @480 MHz | 鹿小班 H743 核心板 |
| 摄像头 | OV5640，8-bit DVP，YUV422/YUYV **400×300** | 板级接线继承 002，I²C4 + DCMI 复用同一组引脚 |
| DCMI → 处理 | 400×300 采集 → 裁剪 **160×120** → SAD 块匹配 | `bsp/bsp_camera.h` 头部注释 |
| USB | USB FS，HID 鼠标，VID `0xCafe` / PID `0x4020` | `usb/usb_desc_defs.h`；`0x40xx` 为 MCU-Agent HID 系列 |
| 调试串口 | USART1，115200 8N1 | 命令集见 `protocol/command_handler.c` |
| 状态 LED | 2 Hz 心跳 | 主机未连接时也能证明主循环存活 |

## 编译

双工具链源集严格对齐：

```bash
# GCC / CMake + Ninja（Debug）
cmake --preset debug
cmake --build build/debug
# Release
cmake --preset release
cmake --build build/release

# 一键脚本
build_oneclick.bat
```

Keil MDK-ARM（ARMCLANG 6.14）：`MDK-ARM/stm32h743.uvprojx`，target `debug`（小写）。

## 本次全仓构建实测（2026-12-07）

| 构建 | 结果 | 资源占用 |
|---|---|---|
| GCC Debug | ✅ 0 error | FLASH 52 148 B（2.49%）· DTCMRAM 59 600 B（45.47%）· RAM_D2 75 KB（26.04%） |
| GCC Release | ✅ 0 error | — |
| Keil MDK-ARM（debug） | ✅ 0 Error / 0 Warning | `Objects\debug\stm32h743.axf` |

> ⚠️ 本工程为**编译级验收**（双工具链构建通过）。摄像头运动跟踪的真机手感、USB 枚举与长按/滚轮行为
> 未在本轮做硬件回归；UART 命令集与 HID 报告结构均有源码级记录，见对应模块头文件注释。

## 目录

```text
app/          调度与主循环（不直接操作外设）
algorithms/   SAD 块匹配、运动滤波
mouse/        输入合并、累加器、按键边沿 FIFO、HID 报告
protocol/     UART 帧解析与命令执行
usb/          描述符、HID 端点封装
bsp/          时钟/引脚/UART DMA/DCMI DMA/按键/日志
MDK-ARM/      Keil 工程 + mdk_target.c（半主机抑制，勿删）
```
