# 015.stm32h743_usb_cdc_msc — ST USB 库 + SD 卡的虚拟 U 盘（MSC + CDC 复合设备）

按 `stm32h7_usb_nand` 复刻：**把 SPI-NAND（含 FTL）换成 TF 卡（SDMMC1）**，
其余功能不变 —— 用 **ST 官方 USB Device 库**（不是 TinyUSB）在同一根 USB 线上
同时提供 **大容量存储（MSC，FAT32 卷）** 与 **虚拟串口（CDC，回环）**，
上电流程仍是「存储就绪 → 挂 FatFs → 无文件系统则格式化 → 自检 → 再启动 USB」。

目标板：**鹿小班 LXB743ZI-P1**（STM32H743ZIT6 LQFP144），依据
`document/stm32h743/LXB743ZI-P1原理图.pdf` 逐脚核对。

---

## 1. 执行流程

```
上电
 └─ bsp_init()                              缓存 / HAL / 时钟 / GPIO / 串口 / 运行灯
     └─ app_init()                          [app/app_main.c]
         ├─ storage_init()                  SDMMC1 初始化 + 卡识别（CMD0/8/ACMD41…）
         ├─ f_mount("0:")                   有卷直接挂载
         │   └─ FR_NO_FILESYSTEM → f_mkfs(FAT32) → 重新挂载
         ├─ 自检                            写 8 KB → 读回逐字节比对 → 删除
         ├─ 卸载卷                          交给 USB 主机独占
         └─ MX_USB_DEVICE_Init()            启动 MSC + CDC 复合设备
             └─ vcom_init()                 虚拟串口回环就绪

主循环 app_poll()
 ├─ storage_poll()     介质维护钩子（SD 直写，当前为空实现，保持与 NAND 版同形）
 ├─ vcom_poll()        虚拟串口：接收缓存取数据 → 原样回发
 └─ bsp_led_poll()     PG7 500 ms 心跳
```

> **USB 必须在文件系统就绪之后启动**：否则主机会在格式化期间探测介质，
> 拿到"未就绪"后放弃并把失败状态缓存下来，盘符要手动"重新扫描"才出来。

串口日志（USART1，115200 8N1，实测）：

```
==============================================
 GMac NestHub :: SD Virtual Disk (MSC + FatFs)
 SDMMC1 4-bit / USB FS composite (MSC+CDC)
 SYSCLK 400 MHz  HCLK 200 MHz
==============================================
[SD  ] type=SDHC/SDXC  csd=0
[SD  ] sectors=62586880  (30560 MiB)  init=10 ms
[BOOT] sd ready in 10 ms
[FAT ] mount 0: -> OK
[FAT ] FAT3  cluster=16 KB  free=30495 MiB  (1 ms)
[TEST] write/read 8KB verify -> PASS (49 ms)
[FAT ] unmounted (卷交由 USB 主机独占)
[USB ] starting composite device (MSC + CDC) ...
[USB ] ready: 30560 MiB 可移动磁盘 + 虚拟串口
```

---

## 2. 硬件与配置核对

| 项目 | 配置 | 依据 |
|---|---|---|
| MCU / 封装 | STM32H743ZIT6 / LQFP144 | 原理图 U1 引脚表（PE2…PE1，143 脚 + PDR_ON 144） |
| 主时钟 | HSE **25 MHz 无源晶振** → PLL1 M=2/N=64/P=2 → **SYSCLK 400 MHz**，HCLK 200，APB 100 | 原理图同时存在 `OSC_25M_IN` 与 `OSC_25M_OUT`（晶振，不是有源时钟）→ `RCC_HSE_ON`；`bsp.c` |
| USB 时钟 | HSI48 + CRS 锁定主机 SOF | `bsp.c` `usb_crs_config()` |
| USB 引脚 | **PA11 = DM（USB0_N）**, **PA12 = DP（USB0_P）**, Type-C 直连 | 原理图网络 `USB0_N/USB0_P` |
| VBUS 检测 | **无**：PA9 在板上是 `USART1_TX`，Type-C 只有 CC1/CC2 5.1K 下拉 | 原理图「USB接口电路」；`usbd_conf.c` `vbus_sensing_enable = DISABLE` |
| D+ 上拉 | **无外部上拉**（仅 OTG 内核内部上拉） | 原理图 DP 直连 PA12，无 1.5K 上拉电阻 |
| SD 接口 | SDMMC1 4-bit：**CK=PC12, CMD=PD2, D0=PC8, D1=PC9, D2=PC10, D3=PC11**，板上 10K 上拉 | 原理图「TF卡座」网络 `SDMMC1_*`；`bsp_sdcard.c` |
| SD 卡时钟 | 内核 PLL1Q = 100 MHz，`ClockDiv = 1` → **HAL 自动钳位**：默认速卡 25 MHz / 高速卡 50 MHz | `bsp_sdcard.c` `SD_CLOCK_DIV` |
| 卡检测 | **无 CD 引脚**：只在启动时探测一次，运行期不做插拔检测 | 原理图 TF 座只有 DAT/CMD/CLK/VDD/VSS |
| 调试日志口 | **USART1 TX=PA9 / RX=PA10**，115200 8N1（SWD/UART 排针 H1） | 原理图 `USART1_TX_PA9 / USART1_RX_PA10` |
| 运行指示灯 | **PG7**，3V3 → R4 1K → LED1 → PG7，**低电平点亮** | 原理图「用户LED，蓝光」 |
| 时基 | SysTick（无 RTOS） | `HAL_Init()` 默认 |

---

## 3. 与 `stm32h7_usb_nand` 的差异

| 项目 | NAND 版 | 本工程 |
|---|---|---|
| 介质 | W25N04KV SPI-NAND（4 Gb） | TF 卡（实测 32 GB SDHC） |
| 接口 | QUADSPI Bank1，60 MHz | SDMMC1 4-bit，25/50 MHz |
| 存储层 | FTL：坏块管理 + 逻辑块映射 + 整块搬迁 + 248 KB 写缓存 | **无 FTL**，扇区直写（见 §4） |
| 容量 | 固定 4008 逻辑块 / 1 026 048 扇区（501 MiB） | 由卡决定，实测 62 586 880 扇区（30 560 MiB） |
| 传输方式 | QUADSPI 轮询 | SDMMC HAL 轮询（CPU 经 FIFO 搬数据） |
| D-Cache 维护 | 不需要（QSPI 无 DMA） | 不需要（SDMMC 也不用 IDMA） |
| 调试串口 | UART4（PA0/PA1） | USART1（PA9/PA10），板上唯一串口 |
| 进程间口 | USART1（PB14/PB15） | 无（本板没有第二路串口） |
| 运行灯 | PH7 | PG7（同样低电平点亮） |
| VBUS | PA9 硬件 VBUS 检测，`vbus_sensing_enable=ENABLE` | 无 VBUS 脚 → `DISABLE`，PA9 归串口 |
| USB 重枚举守护 | `bsp_usb_guard`（D+ 有外部上拉，靠 GPIO 补下降沿） | **删除**：本板 D+ 无外部上拉，`DCTL.SDIS` 有效，无需补脉冲 |
| 时基 | TIM12 | SysTick |
| USB 类 | MSC + CDC 复合（ST 库 + CompositeBuilder） | 同（原样保留） |
| 掉电一致性 | 依赖写缓存回写 + `gen` 仲裁 | 每次 WRITE10 同步写卡，无缓存可丢 |

---

## 4. 存储层：为什么不再需要 FTL

NAND 版需要 FTL，是因为 NAND 的擦除单位是 128 KB 块、同一页只能编程一次、
还有出厂坏块，必须做逻辑块映射 + 整块搬迁 + 写缓存。

SD 卡内部已经有控制器负责磨损均衡、坏块重映射与 ECC，对外表现为
**512 B 随机可写介质**，所以本工程的 `app_storage.c` 退化成一层薄封装：

- 保存"介质是否可用"（MSC 的 `IsReady`、FatFs 的 `disk_status` 都问它）；
- 统计读/写扇区数与错误数，供启动日志打印；
- `storage_flush()` 保留为空操作 —— `HAL_SD_WriteBlocks()` 返回时数据已在卡上，
  没有"最后一次回写窗口"可丢，掉电不会丢最近写入。

---

## 5. 文件清单

| 文件 | 作用 |
|---|---|
| `app/main.c` | 入口：`bsp_init()` → `app_init()` → 主循环 |
| `app/app_main.c/.h` | 启动流程（存储 → 挂载/格式化 → 自检 → USB）、主循环 |
| `app/app_storage.c/.h` | 512 B 扇区层（MSC 与 FatFs 的公共入口） |
| `app/app_vcom.c/.h` | 虚拟串口应用层：主循环取缓存并回发（1 KB/次） |
| `app/usb_device.c/.h` | 复合设备注册（MSC 先占 EP1，CDC 占 EP2/EP3） |
| `app/usbd_desc.c/.h` | 设备/配置/字符串描述符（bDeviceClass=0xEF + IAD） |
| `app/usbd_cdc_if.c/.h` | CDC 接口层：8 KB 接收环缓 + `ClassId` 显式寻址 |
| `app/usbd_storage_if.c/.h` | MSC 7 个回调接到 `app_storage`；INQUIRY = `GMac / NestHub SD U / 1.00` |
| `app/stm32h7xx_it.c` | SysTick / USART1(TXE 排空) / OTG_FS |
| `app/stm32h7xx_hal_conf.h` | HAL 模块裁剪（PCD / SD / UART / RCC / GPIO / PWR / FLASH） |
| `app/syscalls.c` | newlib 最小 glue（`_sbrk` 等） |
| `bsp/bsp.c/.h` | 缓存、时钟树、GPIO 复用、CRS、串口与 LED 装配 |
| `bsp/bsp_sdcard.c/.h` | SDMMC1 驱动：MSP、卡识别、扇区读写、错误恢复 |
| `bsp/bsp_log.c/.h` | USART1 非阻塞日志（1 KB TX 环缓 + TXE 中断） |
| `bsp/bsp_usart.c/.h` | USART1 句柄 + printf 重定向 + 故障态轮询直发 |
| `bsp/bsp_led.c/.h` | PG7 心跳（主循环驱动） |
| `bsp/bsp_fault.c/.h` | HardFault/MemManage/BusFault/UsageFault 现场打印 |
| `bsp/diskio.c` | FatFs 磁盘接口（读写/容量/块大小/时间戳） |
| `bsp/usbd_conf.c/.h` | PCD MSP、LL 回调、类实例静态池、PHY 时钟修复 |
| `third_party/STM32_USB_Device_Library/` | ST USB 设备库（Core + CDC + MSC + CompositeBuilder） |
| `MDK-ARM/stm32h743.uvprojx` | Keil MDK 工程（ARMCLANG，单 target `stm32h743`），源集与 CMake 严格对齐 |
| `MDK-ARM/stm32h743.sct` | Keil 散列文件：FLASH 2 MB + DTCM 数据/栈 + RAM_D1 `.dma_buf`（UNINIT） |
| `MDK-ARM/mdk_target.c` | ARMCLANG 半主机抑制（`__use_no_semihosting` / `__ARM_use_no_argv`） |
| `tools/verify_usb.py` | 端到端验证脚本（U 盘读写 + 目录 + 串口回环，给 PASS/FAIL 计数） |
| `tools/bench_usb.py` | 吞吐基准：顺序写/无缓存顺序读/4 KiB 随机改写/串口满载下的写 |
| `docs/st_usb_msc_sync_cache.patch` | 给 ST MSC 类补 `SYNCHRONIZE CACHE`（0x35/0x91）的补丁 |

---

## 6. 构建与烧录

```bash
cmake --preset debug      && cmake --build --preset debug     # build/debug/
cmake --preset release    && cmake --build --preset release   # build/release/
```

或 `build_oneclick.bat`（`build_oneclick.bat flash` 顺带烧录）。

- 工具链：arm-none-eabi-gcc 15.3.1 + CMake + Ninja，`-Wall -Wextra -Wshadow -Wdouble-promotion`，
  **Debug/Release 双构零警告**（HAL / ST USB 库 / FatFs 为第三方树，按本仓约定用 `-w` 编译）。
- 烧录：`openocd -f openocd.cfg -c "program build/debug/h743_usb_cdc_msc.elf verify reset exit"`
  或 CMake 目标 `flash` / `erase` / `reset`。

| 配置 | text | data | bss | FLASH | DTCMRAM |
|---|---|---|---|---|---|
| Debug (-Og) | 63 428 | 468 | 38 664 | 63 904 B (3.05 %) | 39 128 B (29.85 %) |
| Release (-Os) | 51 984 | 468 | 38 632 | 52 460 B (2.50 %) | 39 096 B (29.83 %) |

> `.bss` 的大头：MSC 类句柄 8 324 B（含 `MSC_BOT_Data[8192]`）、
> VCOM 接收环缓 8 192 B、FatFs 对象、UART 日志环缓 1 KB。

### 6.1 Keil MDK-ARM（ARMCLANG 后端）

与 GCC 并存的一套工程，源集、包含路径、宏定义与 `CMakeLists.txt` **逐项对齐**：

```text
UV4 -r MDK-ARM\stm32h743.uvprojx -t stm32h743 -o build_log.htm
```

```bat
:: 或者直接双击打开工程，或用命令行静默构建
UV4.exe -b -j0 MDK-ARM\stm32h743.uvprojx -t stm32h743 -o build_log.htm
```

- target 名是 `stm32h743`（不是 Debug/Release），传错名字 UV4 会返回 3 且不写日志文件。
- 源集分 6 组 48 个文件：`Application/Startup`(2)、`Application/User`(10，含 `mdk_target.c`)、
  `Bsp`(8)、`Middlewares/FatFs`(3)、`Middlewares/ST USB Device`(9)、`Drivers/STM32H7xx_HAL_Driver`(18)。
- **`app/syscalls.c` 不在 Keil 侧**：它是 newlib/GCC 专用垫片，ARMCLANG 自带堆管理，
  加进去必报 `_sbrk` 未定义。GCC 侧保留，两套源集在这里是**有意不一致**。
- `stm32h743.sct` 与 `sys_startup/stm32h743zi_flash.ld` 描述同一张内存图：FLASH 2 MB、
  DTCMRAM 存数据/栈/堆、RAM_D1 留 `.dma_buf`（UNINIT、32 B 对齐，当前为空但保留）。
- `mdk_target.c` 提供半主机抑制。判据是符号表里没有 `_sys_open/_sys_write`，
  **不要数 BKPT**（C 库和断言都可能带）。

验收：`Objects\stm32h743.axf`，`text 59 700 / data 224 / bss 40 928`，
`0 Error(s), 0 Warning(s)`；烧这条 hex 到板上跑到与 GCC 版相同的日志
（SD 30 560 MiB、`write/read 8KB verify -> PASS`、`[USB ] ready`）。

---

## 7. 验证状态（实机）

验证环境：Windows PC 的 Type-C 口直连板子，盘符 `E:`，虚拟串口 `COM27`；
`tools/verify_usb.py --drive E: --port COM27 --mb 8` → **14 项全 PASS**。

| 项目 | 方式 | 结果 |
|---|---|---|
| 构建零警告 | Debug + Release 全量重建 | ✅ 0 warning / 0 error |
| Keil 后端构建 | `UV4 -r` 全量重建（target `stm32h743`） | ✅ `0 Error(s), 0 Warning(s)`，text 59 700 / data 224 / bss 40 928 |
| Keil 产物上板 | 烧 `MDK-ARM/Objects/stm32h743.hex` | ✅ 日志与 GCC 版一致：SD 30 560 MiB、`8KB verify -> PASS`、`[USB ] ready` |
| SD 卡识别 | 串口日志 + SWD 读 `s_info` | ✅ SDHC/SDXC，62 586 880 扇区 / 30 560 MiB，识别 10 ms |
| FatFs 挂载 | 串口日志（卡内已有 FAT32） | ✅ `mount 0: -> OK`，16 KB 簇，剩余 30 495 MiB |
| 自检（8 KB 写读校验） | 每次上电执行 | ✅ PASS，49 ms |
| USB 复合枚举 | Windows 设备管理器 | ✅ `USB Composite Device` + `USB 大容量存储设备`(E:) + `USB 串行设备`(COM27) |
| 磁盘标识 | `Get-Disk` / INQUIRY | ✅ `GMac NestHub SD U`，32 044 482 560 B |
| 8 MiB 写读完整性 | 写入 + `fsync` + 回读 SHA-256 | ✅ 一致（`f2870496…`） |
| 顺序写吞吐 | 16 MiB 写 + `fsync`，两轮 | **643 / 642 KB/s**（不随写入量退化） |
| 顺序读吞吐 | `FILE_FLAG_NO_BUFFERING` + SHA-256 校验 | **820 KB/s**，内容一致 |
| 4 KiB 随机改写 | 16 KiB 簇内随机 LBA（读-改-写路径） | **505 KB/s ≈ 126 IOPS** |
| 串口双向满载时的写 | COM 1 KB 回环不停 + 写 4 MiB | **413 KB/s**，设备不掉线 |
| 小文件 | 20 × 4 KiB 写入 + 校验 + 重命名 + 删除 | ✅ 20/20，重命名/删除生效 |
| 目录 | 嵌套建目录 + 深层文件 + 递归删除 | ✅ |
| 掉电持久性 | 写 200 KiB → SWD 硬复位 → 重挂载校验 | ✅ SHA-256 一致，文件完好 |
| 虚拟串口回环 | 1 / 64 / 512 / 1024 / 2048 B 逐字节比对 | ✅ 5/5 全一致 |
| 运行灯心跳 | SWD 采样 `GPIOG->ODR` 两次（间隔 700 ms） | ✅ bit7 由 0 翻到 1；`MODER` bit15:14 = 01（输出） |
| USB 内核状态 | SWD 读 `GINTSTS` / `DSTS` | ✅ 插线后出现 SOF（bit3），`DSTS` 有 SOF 帧号 |

### 吞吐明细（`tools/bench_usb.py --drive E: --mb 16 --rounds 2`）

| 用例 | 数据量 | 耗时 | 吞吐 | 备注 |
|---|---|---|---|---|
| 顺序写（第 1 轮） | 16 MiB | 25.50 s | **643 KB/s** | `fsync` 落盘后计时 |
| 顺序写（第 2 轮） | 16 MiB | 25.54 s | **642 KB/s** | 两轮一致 → 无"越写越慢" |
| 顺序读（无缓存） | 16 MiB | 19.99 s | **820 KB/s** | SHA-256 与写入一致 |
| 读回校验 | 16 MiB | 19.96 s | 821 KB/s | MATCH |
| 4 KiB 随机改写 ×200 | 800 KiB | 1.58 s | **505 KB/s** | 约 126 次写/秒（16 KiB 簇的读-改-写） |
| 写 4 MiB + 串口双向满载 | 4 MiB | 9.92 s | **413 KB/s** | 串口 1 KB 回环不停，设备不掉线 |
| 顺序写（长写） | 32 MiB | 50.36 s | **651 KB/s** | 数据量翻倍吞吐不变，无退化 |
| 顺序读（长读） | 32 MiB | 39.95 s | **820 KB/s** | 与 16 MiB 一致 |

上限在哪里：USB 全速（12 Mbit/s）理论 1.15 MB/s，BOT 协议 + 每笔 CBW/CSW 开销后
实测写 640 / 读 820 KB/s，已经接近这条链路的物理上限；换 OTG_HS 才能突破。
串口满载时下降的 35% 是两个接口在分同一条 12 Mbit/s 总线，不是 SD 侧变慢。

---

## 8. 关键实现注记（踩过的坑）

1. **PA9 在这块板上是 USART1_TX，不是 VBUS。**
   CubeMX 按 "VBUS sensing" 生成的 `HAL_PCD_MspInit()` 里有一段把 PA9 配成
   浮空输入的代码，直接搬过来会把刚初始化好的串口 TX 改掉，日志从第一行起就发不出去。
   本工程删掉了这段（`usbd_conf.c` 里有注释说明）。

2. **`vbus_sensing_enable` 必须 `DISABLE`。**
   没有 VBUS 检测脚却保持 `ENABLE`，OTG 内核会认为"没有 VBUS"，停在
   B-session invalid 状态永不连接。关闭后由 LL 置 `GOTGCTL.BVALOEN|BVALOVAL`
   强制会话有效（实测 `GOTGCTL = 0x030900C0`，正好这两位为 1）。

3. **不能用"把 PA12 切成 GPIO 输入读电平"来判断 D+。**
   NAND 版板子 D+ 有外部上拉，这么测有效；本板 D+ 只有内核内部上拉，
   把引脚从 AF 切到 GPIO 输入的同时也切断了 PHY，读回来恒为 0（假低电平）。
   判断"主机是否连上"要看 `GINTSTS.SOF/USBRST` 与 `DSTS.SOFFN`。

4. **轮询（PIO）传输反而消掉了一整类问题。**
   `HAL_SD_ReadBlocks/WriteBlocks` 由 CPU 经 SDMMC FIFO 搬运数据，不是 IDMA，
   因此：D-Cache 无需 `Clean/Invalidate`、缓冲区无需 32 字节对齐、
   而且可以放在 **DTCM**（SDMMC 的 IDMA 根本到不了 DTCM）。代价是 CPU 占用，
   实测 640/815 KB/s，瓶颈在 USB FS + BOT 而不是 SD 接口。

5. **`ClockDiv` 交给 HAL 钳位。** 内核 100 MHz 下写 `ClockDiv = 1`（名义 50 MHz），
   HAL 会按卡的 `CardSpeed` 自动钳到 25 MHz（默认速）或保留 50 MHz（高速卡），
   不需要自己判断卡型。

6. **复合设备必须给两个类各自独立的实例内存。**
   ST 模板的 `USBD_static_malloc()` 永远返回同一块静态数组，
   MSC 句柄（8 324 B，含 `MSC_BOT_Data[8192]`）会把 CDC 句柄（540 B）整个盖住，
   U 盘写数据 + 串口有流量时几百毫秒内 HardFault。本工程把分配器改成按块切分的
   静态池（`bsp/usbd_conf.c`），OTG_FS 走 FIFO 模式，池放 DTCM 的 `.bss` 即可。

7. **挂起回调里必须把 PHY 时钟放回来。**
   ST 模板 `HAL_PCD_SuspendCallback()` 无条件 `__HAL_PCD_GATE_PHYCLOCK()`，
   而 Resume 分支没有对应放行 —— 一旦主机挂起总线（弹出/安全移除），
   PHY 停摆、检测不到 resume 的 K 状态，设备从此失联。本工程在 suspend 与
   resume 里都清掉 `PCGCCTL.STOPCLK`（`low_power_enable = DISABLE`，本来就不休眠）。

8. **MSC 类补 `SYNCHRONIZE CACHE`（0x35/0x91）。**
   ST 的 MSC 类没有这两个命令，主机 `FlushFileBuffers` / 安全弹出会收到
   `ILLEGAL REQUEST` 并被记为"设备不支持 flush"。本工程在 `usbd_msc_scsi.c`
   里回成功（数据本来就同步写卡了），补丁见 `docs/st_usb_msc_sync_cache.patch`。
   注意该文件位于被 `.gitignore` 忽略的 `third_party/`，恢复依赖后需重新打补丁。

9. **LPM 关闭后描述符结构体少一个成员。**
   `USBD_DescriptorsTypeDef` 的 `GetBOSDescriptor` 字段由 `USBD_LPM_ENABLED` 条件编译；
   bcdUSB = 2.00 时主机不会请求 BOS，所以 `USBD_LPM_ENABLED = 0`，
   描述符表只填 7 项（填 8 项会报 "excess elements in struct initializer"）。

10. **本机 OpenOCD 4 MHz 偶发 "unable to connect to the target"，降到 500 kHz 稳定。**
    排查时先怀疑探针速率，不要先怀疑固件 —— 连上后寄存器全部正常。

11. **本机 Windows 上"对已存在的文件 `open(..., 'wb')`"会返回 `PermissionError`（ERROR_ACCESS_DENIED），
    与固件无关。** 换一块完全无关的可移动 FAT 卷（另一台 MSC 设备）复现同样现象，
    同时 SWD 读回 SD 层 `error_count = 0`、`recover_count = 0`（写 9622 次全成功）。
    基准脚本因此每轮先删文件再写（`fresh()`），不要用 `O_TRUNC` 复用同一个文件。

---

## 9. 已知限制

1. **无卡检测脚**：卡只能在启动时识别，运行中拔卡会让后续读写失败并触发一次
   卡重初始化（`bsp_sdcard.c` 的 `sd_recover()`，计在 `recover_count` 里），
   但不会重新枚举 USB。
2. **无 RTC**：`get_fattime()` 返回固定时间（2026-01-01），只影响新建文件的时间属性。
3. **只在"无文件系统"时格式化**：卡里已有 FAT/FAT32/exFAT 不会被改写；
   exFAT 卷 FatFs 不支持，会挂载失败并停在 USB 启动之前（日志明确给出 `FRESULT`）。
4. **单卷**：`FF_VOLUMES = 2`，但只使用 `0:`。
5. **吞吐**：受 USB 全速 + BOT 协议限制（实测顺序写 642 KB/s、顺序读 820 KB/s、
   4 KiB 随机改写 505 KB/s/≈126 IOPS）；想更快只能上 OTG_HS。
   随机小块改写要读-改-写整个 16 KiB 簇，是 FAT32 + 卡内部管理的固有代价。
6. **USB 挂断后重新枚举**：本板 `DCTL.SDIS` 有效，靠 OTG 内核软断开即可；
   但若板子由 ST-Link 供电、Type-C 只当数据线，拔出时 D+ 会随内核复位消失，
   这一路径未做额外守护（NAND 版的 `bsp_usb_guard` 因此删除）。

---

## 10. 依赖与第三方代码

`Drivers/` 与 `third_party/` 按本仓约定被 `.gitignore` 忽略，从环境包恢复：

```
support_tools/env_support_for_stm32h743/
├── Drivers/                                  HAL + CMSIS
└── third_party/
    ├── FatFs/                                FatFs R0.16（含本项目改写的 diskio 走 bsp/diskio.c）
    └── STM32_USB_Device_Library/             ST USB 设备库（Core + CDC + MSC + CompositeBuilder）
```

`STM32_USB_Device_Library` 由 `stm32h7_usb_nand` 工程引入（原始来源为 ST 官方
`STM32Cube_FW_H7` 的 Middlewares），已同时放入
`support_tools/env_support_for_stm32h743.zip`，并打了
`docs/st_usb_msc_sync_cache.patch`。恢复后如发现 `0x35` 又变成 `ILLEGAL REQUEST`，
按该补丁重新打一次即可。
