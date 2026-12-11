# 104.stm32f429_music — STM32F429 音乐播放器

正点原子阿波罗 STM32F429IGT6（实验45 音乐播放实验）的 FreeRTOS + LVGL 重构版。
从 SD 卡的 `0:/MUSIC` 目录读取 **WAV / MP3** 播放到 WM8978，屏幕显示曲名 / 进度条 / 时间 /
目录文件数与可播曲目数，四个按键完成播放控制；插上 USB 线则变成**免驱 U 盘**，
可以直接从电脑往卡里拷歌（见第 7 节）。构建与调试统一走
**CMake + Ninja + arm-none-eabi-gcc + OpenOCD/ST-Link + GDB**。

---

## 1. 硬件与引脚

| 功能 | 引脚 | 说明 |
|---|---|---|
| LED0 / LED1 | PB1 / PB0 | 低电平点亮 |
| 调试串口 USART1 | PA9 (TX) / PA10 (RX) | 115200 8N1，AF7 |
| SAI1_A I2S | PE2 MCLK_A, PE3 SD_B, PE4 FS_A, PE5 SCK_A, PE6 SD_A | AF6，master TX（发送走 SD_A = PE6） |
| WM8978 控制 | PH4 (SCL) / PH5 (SDA) | 位操作 I2C，~250 kHz |
| SDIO microSD | PC8..PC11 D0..D3, PC12 CK, PD2 CMD | AF12，4-bit，**读走 DMA2 Stream6**，写轮询 |
| USB OTG FS | PA11 (DM) / PA12 (DP) | AF10，**Device 模式**，做虚拟 U 盘（12 Mbit/s） |
| LCD NT35510 | FMC Bank1 NE1，16-bit 8080 | `LCD_BASE = 0x60000000 \| 0x0007FFFE`，`lcd_id = 0x8000` |
| SDRAM W9825G6KH | FMC Bank2 (SDNE0)，32 MB | `SDRAM_BASE = 0xC0000000` |
| KEY_UP | PA0 | 下拉输入，按下为高 → **播放 / 暂停** |
| KEY0 | PH3 | 上拉输入，按下为低 → **下一首** |
| KEY1 | PH2 | 上拉输入，按下为低 → **音量 / 5 档** |
| KEY2 | PC13 | 上拉输入，按下为低 → **上一首** |

## 2. 时钟设计

```
HSE 25 MHz
  └─ PLL (M=25, N=336, P=2, Q=7)
       ├─ SYSCLK = 168 MHz ─┬─ AHB  = 168 MHz  (SDRAM / FMC / DMA)
       │                    └─ APB1 = 42 MHz / APB2 = 84 MHz
       └─ PLLQ   = 48 MHz  ──> SDIO + USB（F429 的 48 MHz 只能由 PLLQ 提供）
PLLI2S (N/Q/DIVQ 按时长率查表) ──> SAI_CK ──> MCLK = 256 × Fs
```

**为什么是 168 MHz 而不是 180 MHz**：180 MHz 时 `PLLQ` 只能取 7.5/8 → 45/45 MHz，
不满足 SDIO 要求的 48 MHz；168 MHz 下 `VCO = 336 MHz`，`Q=7` 正好 48 MHz。

**双时基**（关键设计）：

| 时基 | 归属 | 配置 |
|---|---|---|
| SysTick | FreeRTOS 调度器 | `configTICK_RATE_HZ 1000` |
| TIM12 | HAL `HAL_IncTick()` | `TIM8_BRK_TIM12_IRQn`，**抢占优先级 0（最高）** |

TIM12 的中断里只有 `HAL_IncTick()`，不调用任何 `...FromISR()` 接口，所以把它放到
`configMAX_SYSCALL_INTERRUPT_PRIORITY`(=5) 之上是安全的，且能保证 `HAL_Delay()`
在临界区里也不会丢拍。实现见 `app/stm32f4xx_hal_timebase_tim.c`。

## 3. 内存布局

| 区域 | 用途 |
|---|---|
| 内部 SRAM 192 KB | 主栈、普通变量、DMA 描述符 |
| CCM 64 KB | （本工程未使用） |
| SDRAM `0xC0000000` + 0 | **FreeRTOS heap_5 单区域 512 KB**（`ucHeap`） |
| SDRAM `0xC0100000` + 0 | LVGL 堆（`LV_MEM_ADR`） |
| SDRAM 剩余 | LVGL 显示缓冲（800 × 60 × 2 B ≈ 96 KB）、任务栈 |

`vPortDefineHeapRegions()` 必须在 `bsp_sdram_init()` **之后**、任何
`xTaskCreate()/pvPortMalloc()` **之前**调用，否则 FreeRTOS 会拿到一段不存在的内存。

## 4. 初始化顺序（`app/main.c`）

```
HAL_Init()                      // 同时启动 TIM12 时基
system_clock_config()           // 168 MHz / PLLQ 48 MHz
bsp_led_init() -> bsp_uart_init()
bsp_sdram_init()                // 外部 SDRAM 必须先活
vPortDefineHeapRegions()        // 之后才能用 pvPortMalloc
fs_diskio_init()                // FatFs 互斥量
lcd_driver_init()               // FMC + NT35510 + 清屏 + 开背光
sd_card_init() -> lcd_driver_font_init("0:")   // 挂载并从 SD 读 GBK 字库
bsp_wm8978_init() + 音量 + DAC/输出使能
bsp_key_init()
usb_msc_init()                  // OTG FS 引脚/时钟 + tusb_init()（要先有 heap）
app_ui_init() -> audio_player_start() -> app_ui_start() -> usb_msc_start()
__set_BASEPRI(0); __enable_irq(); vTaskStartScheduler()
```

`__set_BASEPRI(0)` 是必需的：FreeRTOS V11 在进入调度器前最后一次临界区会留下
BASEPRI，若不清零，TIM12 中断会被屏蔽，`HAL_GetTick()` 停走。

## 5. 数据通路

```
SD 卡 (SDIO 读=DMA2_Stream6 / 写轮询) -> FatFs -> track_decoder ─┬─ wav_decoder : 16/24 bit -> 16-bit stereo
                                             └─ mp3_decoder : minimp3   -> 16-bit stereo
                                             -> audio_player
                                             ├─ DMA2_Stream3 双缓冲 (M0AR/M1AR, CIRC)
                                             └─ SAI1_A_DR -> PE2..PE5 -> WM8978 -> 耳机/喇叭
LVGL 8.3.11 (SDRAM 堆) -> lv_port_disp -> lcd_color_fill() -> FMC -> NT35510
```

- **解码层与播放层解耦**：`track_decoder` 对外只暴露「16-bit 立体声 PCM + Fs」，
  播放引擎不知道源文件的格式；加格式只动 `track_decoder.c` 的分派，不动 `audio_player.c`。
- **音频缓冲**：每半缓冲 4096 B，DMA 传输完成中断 `DMA2_Stream3_IRQHandler` →
  `bsp_sai_dma_irq_handler()` → 应用回调释放信号量；实际填充在任务上下文做（FatFs 不可重入）。
- **暂停**：不停止 SAI/时钟链，而是向空闲半缓冲写 0 —— 恢复时无爆音、无重新同步开销。
- **上电静音 / 播放才打开**：`bsp_wm8978_init()` 结束时把信号链**全部关掉**
  （R3 的 DAC 位、R50/R51 混合器、R52~R55 音量全置静音）。原因很直接：SAI 要等到
  第一首曲子才配置，那时**没有 MCLK**，一个已使能的 DAC 会自由振荡、把噪声直接送进喇叭——
  这就是每次开机听到的那一下杂音。播放路径在 `bsp_sai_play()` 之后 20 ms
  （`AUDIO_UNMUTE_DELAY_MS`，先让输出级稳定在真正的 0 采样上）才调
  `bsp_wm8978_unmute()` 打开；每首结束先 `bsp_wm8978_mute()` 再 `bsp_sai_stop()`，
  避免下一首 `HAL_SAI_DeInit()` 抽掉时钟时又冒一下。R1 (VMIDSEL/BIASEN) 之后留
  50 ms 让 VMID 稳定再开输出级，压掉上电"啪"声。
- **单声道处理**：SAI 配置为 stereo master（2 slot/帧），单声道源会被复制到左右两个 slot，
  否则每帧吃掉 2 个源采样 → **2 倍速**。WAV 与 MP3 共用这条规则。
- **播完切歌**：读到 EOF 后先 `vTaskDelay` 让最后半缓冲播完，再切下一首（循环列表）。

### 5.1 MP3 支持要点

| 项目 | 取值 | 原因 |
|---|---|---|
| 解码器 | minimp3（单头文件，CC0） | 无动态内存、无系统调用，DCT 表全静态 |
| 配置 | `MINIMP3_ONLY_MP3` + `MINIMP3_NO_SIMD` | 省 ~40 KB 表；Cortex-M4 的 NEON 路径不适用 |
| 编译选项 | 仅该文件 `-mfloat-abi=softfp -mfpu=fpv4-sp-d16` | 解码是 float 实现；工程其余仍是 `soft` ABI，FPU 由 `vPortEnableVFP()` 使能 |
| 输出 | 16-bit stereo LE | 与 WAV 路径、SAI slot 配置统一 |
| 内存 | `s_mp3` ≈ 26 KB（`.bss`，内部 SRAM） | 见下两条 |

两处必须知道的实现细节：

1. **本地补丁**：上游 `mp3dec_decode_frame()` 在**栈上**放 `mp3dec_scratch_t`（16 256 B）。
   在 3 KB 的播放任务栈上点击 MP3 立刻 HardFault（栈溢出）——这就是「一点 MP3 就死机」
   的根因。本工程把它改成 `static`（进 `.bss`），并把 `AUDIO_TASK_STACK` 提到 6 KB 留余量。
2. **自己分帧，不要把整窗喂给解码器**：若一次传入的缓冲尾部截断了一个帧，minimp3 会
   `memset(dec, 0, ...)` 清掉 Layer III 的 **bit reservoir**，后续依赖它的帧会静默失败，
   表现为「只解出 76% 时长」。`mp3_decoder.c` 因此自己解析帧头、每次只喂完整一帧
   （`mp3_need()` → `mp3_parse_header()` → `mp3dec_decode_frame()` → `mp3_consume()`）。
   修前 385 帧里 87 帧被判 junk，修后 385/385，时长与 ffmpeg 偏差 < 1%，波形相关性 0.999998。

每首 MP3 播完会打印解码开销，用来判断还剩多少实时余量：

```
[MP3 ] decoded 277 s in 41235 ms (14% of realtime)
```

## 6. 按键与界面

| 按键 | 动作 |
|---|---|
| KEY_UP (PA0) | 播放 / 暂停 |
| KEY0 (PH3) | 下一首 |
| KEY1 (PH2) | 音量：5 档循环，到 1 或 5 处**换向**（1→5 后再 5→1），不跳回 |
| KEY2 (PC13) | 上一首 |
| 曲目结束 | 自动下一首（列表循环） |

音量档位映射到 WM8978 的 6 bit 衰减字段（0 = −57 dB、57 = 0 dB、63 = +6 dB）：

| 档 | 1 | 2 | 3（默认） | 4 | 5 |
|---|---|---|---|---|---|
| 寄存器码 | 45 | 51 | 55 | 58 | 61 |
| 增益 | −12 dB | −6 dB | −2 dB | +1 dB | +4 dB |

耳机（R52/R53）与喇叭（R54/R55）同步调整；最高档不用 63，避免小板载喇叭削顶。
界面左下角显示 `VOL n/5`。

按键为 `bsp_key_scan()` 轮询 + 2 次连续采样一致才生效（按下降沿触发，长按不重复）。
界面为深色单屏：

```
MUSIC PLAYER
┌───────────────────────────────────────────────┐
│ 大海-张雨生.mp3                                │
│ [██████████-------------------------]         │
│ 00:41                                  04:37  │
│ PLAYING                      MP3 44100 Hz / 16 bit │
│ FILES 12   MUSIC 12   NOW 11/12               │
└───────────────────────────────────────────────┘
KEY_UP: play/pause   KEY0: next   KEY1: volume   KEY2: prev      VOL 3/5
```

- `FILES n` = 目录里的**普通文件总数**，`MUSIC m` = 其中**可播数目**（`.wav` + `.mp3`），
  两者不等就说明有文件扩展名不支持（`.APE/.flac/.txt` 等）或文件名损坏。
- `NOW i/n` = 当前曲目在播放列表中的位置。
- 曲名超长自动滚动；中文字形来自 SD 卡 `0:/SYSTEM/FONT/GBK{12,16,24,32}.FON`，
  ASCII 来自编译期字模表。

## 7. USB 虚拟 U 盘（数据传输模式）

插上 USB 线，板子作为一个**免驱 U 盘**出现，电脑直接读写 `0:/MUSIC` 里的文件；
拔线自动回到播放界面。TinyUSB 0.21 device 栈 + MSC 类，存储后端就是那张 SD 卡。

```
PC ──USB── OTG_FS(PA11/PA12, FS 12 Mbit/s) ── TinyUSB usbd + msc_device
                                                  │ tud_msc_read10/write10_cb
                                                  ▼
                                          bsp_sdio_read_blocks（DMA2_Stream6）
                                          bsp_sdio_write_blocks（轮询，原始扇区）
```

### 7.1 SDIO 读路径（DMA2 Stream6）

写路径保持轮询：只有 USB MSC 的 write10 会用到，且 TX FIFO 没有溢出风险。

读路径有两个必须绕开的硬件行为，都是实测出来的：

| 现象 | 实测数据 | 处理 |
|---|---|---|
| 每个 burst 结尾少搬 4 个字（16 B），`NDTR` 停在 4、`TC` 永不置位 | `NDTR=128 → 4`，`DATAEND=1`，`CR.TCIE` 仍为 1 | SDIO 关闭数据通路时撤掉 DMA 请求。在 `SDIO_IRQHandler` 里、**HAL 清 `DCTRL.DTEN` 之前**，按 `NDTR` 从 `SDIO->FIFO` 手工取走这几个字 |
| `SDIO->FIFOCNT` 报告 0，但 FIFO 里其实有那 4 个字 | 读 `FIFOCNT` = 0，盲读 4 个字后 `tail` 出现 `AA55`（MBR 签名） | 不能用 `FIFOCNT` 做判据，直接按 `NDTR` 盲读 |
| 开机阶段（`vTaskStartScheduler()` 之前）两个中断都被内核 `BASEPRI` 屏蔽 | 只用中断时：`f_mount rc=13`，`done=0 de=0` 超时 | 此阶段改为寄存器轮询：`NDTR` 停止变化 3 ms 即判定 burst 结束，取走尾巴后用 `HAL_SD_Abort()` 收尾 |

失败处理：`HAL_SD_Abort()` 之后重试，**最多重试 2 次（共 3 次尝试）**。读是幂等的，重放同一段永远安全。

> **为什么不是 DMA2 Stream3**：AN4031 Table 2 把 SDIO 同时列在 Stream3 Ch4 和 Stream6 Ch4 上。
> Stream3 已经归 SAI1_A TX（音频双缓冲）所有，而一条 stream 只能服务一个 channel，
> 所以 SDIO 读放 Stream6 —— 两条路径互不干扰，各自播放/读卡时都不用重新配置。

### 7.2 状态机与四步交接

| 步骤 | 谁做 | 动作 |
|---|---|---|
| 1 | `tud_mount_cb()` | 主机完成枚举（SET_CONFIGURATION）→ 只置标志，交接在 USB 任务里做 |
| 2 | `audio_player_set_usb_mode(true)` | 播放引擎在下一个 DMA 边界（44.1 kHz/16 bit 下约 23 ms）中断当前曲目、关文件、停 SAI |
| 3 | `audio_player_is_parked()` | 播放任务已完全退出 SD 访问（等不到就 2 s 超时强夺） |
| 4 | `fs_usb_session_begin()` | **取走且在整场会话中一直持有 FatFs 互斥量**；任何其它任务的 `fs_lock()` 都会阻塞 |

只有第 4 步完成后才置 `s_owned`，MSC 回调才开始应答；主机在此之前收到
`TEST UNIT READY = not ready`，会自动重试，几十毫秒后就正常了——不会超时、不会复位。

退出是同一张表倒着走：`s_owned=0` → `fs_usb_session_end()` → `sd_card_remount()`
（主机可能改过 FAT）→ `playlist_clear()` → 放开播放引擎 → 状态才回 IDLE。

### 7.3 为什么必须"持有互斥量"而不是"设个标志"

FatFs 与 SDIO 轮询驱动都不可重入，且 SD 卡同一时刻只能有一个主人。用标志位只能
挡住"讲规矩的"调用者，挡不住恰好已经进到 `f_read()` 里的那个；把互斥量一直攥在手里，
才能保证会话期间**没有任何人**能碰到卡。代价是：会长时间用卡的模块（音频流）必须靠
自己的标志提前撤出，卡在 `fs_lock()` 里的情况只是最后的兜底。

顺带一个副作用：可选的读取方（GBK 字库）在 `fs_usb_session_active()` 时直接
`RT_FAIL`，字形画成空白，而不是让 UI 任务阻塞整场传输。退出去重开字库同理改成
**带超时 + 绘制路径按需重试**，见 7.4 末尾。

### 7.4 断开检测

三条判据，任一条成立就把卡还给播放器：

| 判据 | 覆盖的场景 |
|---|---|
| `tud_umount_cb()` | 总线复位 / 拔线，事件式，最可靠 |
| 每 20 ms 轮询 `tud_mounted()` | 漏了 umount 事件的兜底 |
| **6 s 内没有任何 SCSI 命令** | Windows 里"弹出"卷、主机不再访问、半死的线缆 |

第三条必须**整场会话都有效**——一旦在"主机已挂载卷"之后把它关掉，弹出的卷本来就
不再发命令，定时器永远不会到点，画面就永远卡在传输页（这正是之前的 bug）。

阈值实测依据：Windows 对可移动卷约每 0.3~1 s 发一次 TEST UNIT READY，6 s 有 6 倍以上
余量；反过来，能攒够 6 s 静默就说明主机真的不再用了。

反向自愈：释放后 2 s 内忽略主机命令（那是"在途"命令），之后若主机又开始发命令，
说明这次是误判（PC 休眠 / 忙），`note_host_command()` 会置 `s_evt_reenter`，
任务循环重新走一遍四步交接把卡拿回来——不需要拔插线缆。

### 7.5 传输页面

进入时抓一次快照，**不实时刷新**：会话期间 FAT 归主机，再去读既是错的也是总线冲突。

容量用 `fs->free_clst`（挂载时从 FSInfo 读到的空闲簇数）直接算，**绝不在交接时扫 FAT**：
16 GB 卡脏 FSInfo 时 `f_getfree()` 要读 ~16 MB 扇区，几十秒的轮询 SDIO 会把主机直接拖到超时。
拿不到空闲簇数就只在簇数 ≤ 64K（即 FAT12/16 表 ≤ 128 KB，几百毫秒）时才退化成 `f_getfree()`，
否则显示 `TOTAL -- MB`——宁可承认不知道，也不卡住交接。

```
USB STORAGE
┌───────────────────────────────────────────────┐
│ DATA TRANSFER                                 │
│ The SD card is shared with your PC.           │
│ TOTAL 7450 MB   USED 1234 MB                  │
│ [███------------------------------------]     │
└───────────────────────────────────────────────┘
USB CONNECTED
COPY FILES FROM YOUR PC.  UNPLUG THE USB CABLE TO RETURN TO THE PLAYER.
```

页面文字**故意只用 ASCII**：中文字形是画的时候从 SD 卡 `GBKxx.FON` 里取的，
而这时卡在电脑手里——取不到就是空白（见 7.2）。

另一个坑：切页后**必须把旧屏 `LV_OBJ_FLAG_HIDDEN` 掉**，不能只是 `lv_scr_load` 换过去。
LVGL 8 的 `lv_obj_area_is_visible()` 会放行 `disp->prev_scr` 上的失效请求，而 `prev_scr`
要等到下一次 load 才清——播放页那个循环滚动的曲名会一直往传输页上刷脏区。

**退出顺序：先切页，再重开字库。** 主机可能换过卡、删过 `SYSTEM/FONT`，所以缓存
字形必须先丢；但重开字库要拿 FatFs 锁（USB 会话结束前一直被占着）再读 5 个文件，
`lcd_driver_font_init()` 是无限等锁的——把它放在 `lv_scr_load()` 前面，UI 任务就会
停在"画面还是传输页、音乐已经恢复"的状态，这正是"检测到 USB 变化但不切页"的表现。

现在的做法：

```
lv_font_gbk_reset_cache();                       // 旧卡的字形不能再用
lv_scr_load(s_screen_player);                    // 切页：纯 LVGL，不会阻塞
lcd_driver_font_init_timeout(FS_VOL_SD, 200);    // 带超时重开，失败不算错
```

`lcd_driver_font_init_timeout()` 超时返回 `RT_FAIL` 时**不关已打开的句柄**（状态不破坏），
只把请求的卷号记进 `s_font_want` 并置 `s_font_stale`；之后每次取字形失败都会**在绘制路径里
按需重试**（`fs_try_lock(20 ms)`，3 s 内最多一次），所以页面先出来、中文随后补齐，最坏情况
只是暂时空白，绝不会卡住 UI。`s_font_stale` 在成功打开后自动清零，字库真被删掉时也只留下
每 3 s 一次的静默尝试。

### 7.6 代码位置

| 文件 | 职责 |
|---|---|
| `app/tusb_config.h` | 设备模式 / FS / MSC / 4 KB 端点缓冲，**GCC 与 Keil 共用同一份** |
| `app/usb_msc.c` | 描述符、MSC 回调（扇区读写 + 对齐/非整块弹跳）、交接状态机、USB 任务 |
| `bsp/bsp_usb_device.c` | OTG FS 时钟、PA11/PA12(AF10)、NVIC（优先级 = `configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY`） |
| `app/fs_diskio.c` | `fs_usb_session_begin/end`、`fs_try_lock` |
| `app/audio_player.c` | `usb_mode` / `parked` 协作与曲目中断 |
| `app/app_ui.c` | 双屏切换；先切页再 `lcd_driver_font_init_timeout()` 重开字库 + 清字形缓存 |
| `bsp/bsp_lcd_text.c` | `lcd_driver_font_init[ _timeout]()`、`s_font_stale`/`s_font_want` 的绘制路径按需重开 |
| `bsp/bsp_sdio.c` | SDIO 读 = DMA2 Stream6（尾部抢救 + Abort 重试 2 次），写 = 轮询 |
| `app/stm32f4xx_it.c` | `DMA2_Stream6_IRQHandler` / `SDIO_IRQHandler` → `bsp_sdio_*_irq_handler()` |

## 8. 构建

```bash
# 依赖：arm-none-eabi-gcc >= 13、CMake >= 3.20、Ninja、OpenOCD、ST-Link 驱动
cmake -S . -B build     -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build

cmake -S . -B build_rel -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build_rel
```

- `-Wall -Wextra`，Debug / Release 双构**零警告**。
- `-DENABLE_PRINT_LOG=OFF` 可整体关掉 `PRINT_LOG()`（串口日志）。
- 一键脚本 `build_oneclick.bat`（configure / build / clean / flash）。
- VSCode：`Ctrl+Shift+B` 构建，F5 选 `Debug (OpenOCD + ST-Link)`（`.vscode/launch.json`）。

当前占用（全量重编，双构零警告）：

```
Debug    FLASH: 250924 B / 1 MB (23.93%)   RAM: 87496 B / 192 KB (44.50%)
Release  FLASH: 282268 B / 1 MB (26.92%)   RAM: 87512 B / 192 KB (44.51%)
```

RAM 里 ~26 KB 是 MP3 解码器的静态状态（`s_mp3`：16 KB minimp3 scratch + 5 KB 输入窗 +
4.5 KB PCM 暂存），~8 KB 是 USB 侧（4 KB MSC 端点缓冲 + 4 KB USB 任务栈），
Debug 版另含 FreeRTOS `configASSERT` 与日志字符串。

### 8.1 MDK-ARM（Keil）

工程文件不手工维护，单一真值仍是 `CMakeLists.txt`：

```bash
python MDK-ARM/gen_uvision.py    # 重写 .uvprojx / .uvoptx / .sct / startup
```

脚本先做一致性校验：`GROUPS` 里列的文件必须存在，`app/`（含 `app/ui/`，若存在）与
`bsp/` 下每个 `.c` 都必须进工程（唯一例外是 `syscalls.c`，见下表），否则直接报错退出。
**增删源文件后必须重跑一次**，否则 Keil 侧会与 GCC 侧悄悄漂移。

构建（GUI 打开 `MDK-ARM/stm32f429_music.uvprojx`，或命令行）：

```bash
"C:\Keil_v5\UV4\UV4.exe" -b MDK-ARM/stm32f429_music.uvprojx -j0 -o build.log
```

当前占用（AC6 6.14、全量重编、零错误零警告，264 个文件 / 28 个分组）：

```
Code=179636  RO-data=70356  RW-data=424  ZI-data=609880
FLASH 250272 B（.bin）/ 1 MB（23.9%）   RAM 86016 B / 192 KB（43.8%）   堆 512 KB 在 SDRAM
```

与 GCC 构建的差异（每条在脚本里都有注释）：

| 项 | GCC | MDK-ARM |
|---|---|---|
| 启动文件 | `sys_startup/gcc/startup_stm32f429xx.s` | 脚本复制 `sys_startup/arm/…`，**不改向量表** |
| 向量表指向 | `SVC_Handler` / `PendSV_Handler` / `SysTick_Handler` | 同左：`FreeRTOSConfig.h` 把 `vPortSVCHandler` 宏映射成 `SVC_Handler`，`port.o` 的强定义覆盖启动文件的 `[WEAK]` 桩 |
| 标准库 | newlib-nano + `app/syscalls.c` | MicroLIB + `MDK-ARM/mdk_target.c`（禁 semihosting、`fputc`→`uart_write`），`syscalls.c` 不入工程 |
| FLASH 驱动 | 只需 `hal_flash.c`（`-ffunction-sections --gc-sections` 丢掉未用函数） | 必须补 `hal_flash_ex.c`，否则 `FLASH_Erase_Sector` / `FLASH_FlushCaches` 未定义 |
| 分散加载 | `sys_startup/STM32F429IGTx_FLASH.ld` | `MDK-ARM/stm32f429_music.sct`（脚本生成，`umfTarg=0` 才不会被 uVision 自动生成的覆盖） |

`app/sdram_heap.c` 的堆段名按工具链分叉（`.freertos_heap` / `.bss.freertos_heap`），
两侧链接脚本同时兼容两个名字：

- **armclang** 只有看到 `.bss` 前缀才把段标成 ZI。否则生成 512 KB 的 PROGBITS 段，
  armlink 会给它一个 `LR_IROM1` 内的加载地址，`__main` 在 FMC 初始化之前就把它拷到
  `0xC0000000` → HardFault（`UNINIT` 只跳过 ZI 清零，拦不住 PROGBITS 拷贝）。
- **GCC** 反而不能用 `.bss` 前缀：链接脚本 `.bss` 输出段的 `*(.bss*)` 会抢先把它收走，
  实测 `region RAM overflowed by 406504 bytes`。

## 9. 烧录与调试

```bash
# 命令行烧录（务必用 .elf，OpenOCD 会自己算校验）
openocd -f openocd.cfg -c "program build/stm32f429_music.elf verify" -c "reset halt" -c "shutdown"
```

**不要**用 `-c "init; reset run; shutdown"` 一次性跑完：实测这样之后 PC 可能停在
`0x1FFFxxxx`（ROM 引导区）、`USART1_CR1 = 0`，应用根本没启动。可靠做法是先
`program ... verify` + `reset halt`，再单独 `resume`。

串口：`COM12`，115200 8N1。正常启动日志：

```
=== STM32F429 music player ===
[SDRAM] init OK
[LCD ] controller ID = 0x8000
[LCD ] active GRAM window 800x480 (dir 1, MADCTL 0xA0)
[SD  ] SDIO init OK (30436 MB, block=512)
[SD  ] mounted 0:
[FONT] GBK glyph files loaded from SD
[CODEC] WM8978 configured, output muted (volume 3/5)
[UI  ] LVGL 8.3.11 screen up (800x480)
[PLAY] 12/12 file(s) playable in 0:/MUSIC
[WAV ] 22050 Hz 1 ch 16 bit, 37 s
[SAI ] 22050 Hz / 16-bit ready (2048 items per half)
[PLAY] now playing: 0001.A_New_Hobby.wav
...
[MP3 ] 44100 Hz 2 ch 320 kbps, 277 s
[SAI ] 44100 Hz / 16-bit ready (2048 items per half)
[PLAY] now playing: 大海-张雨生.mp3
```

正常播放期间串口是**静默**的（不逐帧打印），只在切歌 / 按键 / 出错时输出。

## 10. SD 卡目录要求

```
0:/MUSIC/*.wav              // PCM 16/24 bit，单/双声道，任意常用采样率
0:/MUSIC/*.mp3              // MPEG-1/2/2.5 Layer III，CBR/VBR 均可，ID3v2 自动跳过
0:/SYSTEM/FONT/GBK12.FON    // 可选：没有则中文曲名不显示
0:/SYSTEM/FONT/GBK16.FON
0:/SYSTEM/FONT/GBK24.FON
0:/SYSTEM/FONT/GBK32.FON
```

扩展名大小写不敏感。播放列表在启动时扫描一次（最多 64 首，按名字排序）；换卡后需复位。
UI 上的 `FILES / MUSIC` 就是「扫描到的文件数 / 其中可播数」。

## 11. 目录结构

```
app/     main.c  system clock  FreeRTOSConfig.h  UI 播放引擎  track_decoder  WAV/MP3 解析
         播放列表  FatFs 胶水  usb_msc（U 盘）+ tusb_config.h
bsp/     SDRAM  SDIO  LCD(FMC)  LCD 文字/字库  SAI  WM8978  USB(OTG FS)  IIC  KEY  LED  UART
third_party/  FreeRTOS V11.1.0  LVGL 8.3.11  FatFs  minimp3  TinyUSB 0.21  CMSIS  HAL
cmake/   arm-none-eabi-gcc.cmake（工具链文件）
sys_startup/  GCC / ARM(Keil) / IAR 三套启动文件 + 链接脚本
MDK-ARM/ gen_uvision.py（生成 Keil 工程） mdk_target.c（MicroLIB 胶水） .uvprojx/.sct
```

## 12. 踩过的坑（值得记住）

1. **NT35510 是 480×800 面板**。横屏必须 `MADCTL(0x3600) = 0xA0`（MV=1 转置）
   且窗口设 800×480；若沿用 `MADCTL = 0x00` 又设 800 宽窗口，X 地址超过 479 会回卷，
   表现为「图形能显示但整体错乱」。`lcd_display_dir()` / `lcd_scan_dir()` 里按
   `dir` 做的镜像表 + bit5 交换宽高就是为此。
2. **单声道 WAV × stereo SAI = 2 倍速**。采样率对不代表速度对，帧率才是推流速率。
3. **`FF_LFN_UNICODE` 决定 `TCHAR` 宽度**。设 `1`（UTF-16）会让所有 `f_open()`
   参数变成 `WCHAR*` 而编译报指针类型不兼容；与 LVGL 的 UTF-8 对齐要用 `2`。
4. **FreeRTOS heap_5 + 外部 SDRAM** 的顺序是硬约束（见第 3 节）。
5. **`file(GLOB)` 收源文件时新增 `.c` 必须重新 `cmake -S -B` 配置**，否则链接报未定义。
6. **minimp3 的 16 KB scratch 在栈上**（上游实现），3 KB 播放栈一点 MP3 就栈溢出 HardFault；
   本工程改成 `static` 并把播放任务栈提到 6 KB。
7. **MP3 必须自己分帧**：整窗喂进 `mp3dec_decode_frame()` 时尾部截断会让它清空
   bit reservoir，后续帧静默丢失（表现为只播出约 76% 时长）。
8. **float 解码器要单独开 softfp**：`-mfloat-abi=softfp -mfpu=fpv4-sp-d16` 只加在
   `minimp3.c` 上；全工程改用 softfp 会牵动所有库的 ABI，FPU 也要靠 `vPortEnableVFP()` 打开。
9. **SDIO 传输被调试器打断会粘住 `FR_DISK_ERR`**：用 GDB 在播放中 `halt` 半途会
   让 FatFs 之后每次 `f_open()` 都返回 `rc=1`，整卷不可用直到重新挂载。
   `audio_task` 现在连续 3 首读失败就 `playlist_clear()` + `sd_card_invalidate()` 重挂载，
   不会再无限刷日志假装"死机"。
