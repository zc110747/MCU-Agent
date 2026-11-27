# ESP32-S3 串口转 WiFi 模块（AT 命令固件）

把 ESP32-S3 做成一颗标准的「串口转 WiFi 模组」：主机（MCU 或 PC）通过 UART 发 AT 命令，
模组负责联网、建 TCP/UDP 连接、透传收发。基于 **ESP-IDF v6.1 + FreeRTOS**，
AT 语法对齐 **ESP-AT**，上位机脚本与文档可以基本照搬。

| 项目 | 值 |
|------|-----|
| 目标芯片 | ESP32-S3-WROOM-1 **N16R8**（16 MB Flash / 8 MB PSRAM） |
| 框架 | ESP-IDF v6.1.0，FreeRTOS（双核，`CONFIG_FREERTOS_HZ=1000`） |
| AT 通道 | UART0 `GPIO43(TX)/GPIO44(RX)`，经 CH343P 到 Type-C「USB1」 |
| 日志通道 | 原生 USB-Serial-JTAG `GPIO19/20`，Type-C「USB2」 |
| 固件占用 | Flash Code 622 KB + Data 130 KB（app bin 865,664 B，4 MB 分区余 79%）；DIRAM 122,770 / 341,760 = **35.9%**（余 219 KB） |
| 编译告警 | **0**（`-Wall -Wextra -Werror`） |
| 真机回归 | **40 PASS / 0 FAIL / 1 SKIP**（skip 项是 Windows 防火墙导致，非固件问题，见 §7） |

---

## 1. 为什么不用官方 ESP-AT

官方 `espressif/esp-at` 的 README 明确写着：

> **ESP-AT will not support ESP32-S3 and ESP32-H2 series of chips.**

支持列表只到 ESP32 / C2 / C3 / C5 / C6 / C61 / S2。所以「在官方项目上迭代」这条路对 S3 不存在，
本工程基于 ESP-IDF 自己实现 AT 引擎，但**命令语法、响应格式、URC 名称尽量与 ESP-AT 一致**，
主机侧的历史经验仍然可用。与 ESP-AT 的差异集中在 §8 和 `doc/at_commands.md` 末尾，逐条列明。

---

## 2. 硬件

依据 `document/esp32s3/ESP32-S3-SCH-V1.4.pdf`（ESP32-S3-COREBOARD V1.4）：

| 资源 | 连接 | 本固件用途 |
|------|------|-----------|
| USB1 → **CH343P** | `U0TXD/U0RXD` = GPIO43/44，DTR/RTS 驱动 EN/IO0 自动下载电路 | **AT 命令与数据通道**（PC 上枚举为 COM21） |
| USB2 → 原生 USB OTG | `GPIO19(D-)/GPIO20(D+)` | **console / 日志**（USB-Serial-JTAG，COM22） |
| RGB LED | **GPIO48** WS2812B | 状态指示（见下） |
| BOOT 键 | **GPIO0**（10k 上拉） | 长按 3 s = 恢复出厂并重启 |
| RST 键 | CHIP_PU | 复位 |
| TX/RX 指示灯 | UART0 上的 LED2 ×2 | 反映 AT 通道实际收发（硬件自带，固件无需操作） |
| 电源 | CJ6107A33GW 3.3 V LDO | 5 V 输入 |

**两个 USB 口不是等价的，插错会「打不开串口」或「看不到日志」：**

* 烧录、发 AT 命令 → 用 **USB1（CH343P）**
* 看日志、`idf.py monitor` → 用 **USB2（原生 USB）**

> 上电瞬间 ROM bootloader 仍会往 UART0 打几行 `ESP-ROM:...` 横幅——这是芯片 ROM 行为，
> 无法关闭。固件在 `host_uart_init()` 里 `uart_flush_input()` 把它清掉，之后 AT 通道才归解析器所有。
> 主机侧只需要容忍复位后第一屏这几行。

### LED 语义

| 颜色 | 含义 |
|------|------|
| 红色慢闪 | 没有 WiFi 连接 |
| 蓝色快闪 | STA 正在关联 |
| 绿色常亮 | STA 已拿到 IP |
| 品红慢闪 | 仅 SoftAP 模式 |
| 青色常亮 | 至少有一个 socket 连接 |
| 白色常亮 | 透传模式中 |

---

## 3. 软件结构

```
components/
  at_core/     AT 引擎：行组装、命令表分发、参数拆分、OK/ERROR、URC 串行化、
               CIPSEND 定长收数、透传状态机（+++ 逃逸）
  host_port/   主机字节泵：UART0 驱动 + 20 ms 轮询喂 at_core，运行时可改波特率
  at_wifi/     CWMODE / CWJAP / CWLAP / CWSAP / CWLIF / PING，WiFi 事件 → URC
  at_net/      CIPMUX/CIPMODE/CIPSTART/CIPSEND/CIPCLOSE/CIPSERVER/CIPSTO/
               CIPDINFO/CIPSTATUS，socket 链路表 + select 收数任务 + 透传桥
  at_sys/      AT+RST / +GMR / +RESTORE / +UART_CUR / +UART_DEF / +SYSRAM
  cfg_store/   NVS 配置（串口参数、SSID/密码、AP 参数、cwmode、mux）
  board/       WS2812 状态灯（RMT）+ BOOT 键长按恢复出厂
main/app_main.c  上电顺序（见文件头注释）
```

依赖方向单向：`at_core` 不认识 UART/WiFi/socket，只被喂字节、通过绑定函数吐字节。
这也是把主机口从 UART 换成 **SPI 从机**时要动的唯一一处（`host_port`）。

### 任务表

| 任务 | 优先级 | 栈 | 职责 |
|------|--------|-----|------|
| `host_rx` | 12 | 4096 | 读 UART0，20 ms 超时轮询 → `at_core_feed()`；顺带驱动 `+++` 尾随静默判定 |
| `at_urc` | 10 | 4096 | 输出 URC（受 hold 门控，保证不切断命令响应） |
| `net_rx` | 9 | 4096 | select 收数 → `+IPD` 帧 / 透传直写 UART；CIPSERVER 接入；CIPSTO 超时 |
| `at_cmd` | 8 | 8192 | 逐条执行 AT 命令（CWJAP 最长阻塞 15 s） |
| `board_led` / `board_btn` | 3 / 4 | 3072 / 2560 | 状态灯、长按恢复出厂 |

### 三个「不这么做就会出奇怪 bug」的设计点

1. **响应必须整帧原子**。`+IPD,<id>,<len>:` 之后是定长二进制负载，一旦 URC 插进负载中间，
   主机的字节计数就永久错位。所以：所有输出走单一互斥 + 整帧写；命令执行期间 URC 被 hold，
   且 **终止符（OK/ERROR）在 hold 释放之前写**，否则 URC 会抢在 OK 前面。

2. **命令任务与解析器必须握手**。主机允许一次写入 `AT+CIPSEND=4\r\n` + 4 字节负载；
   如果 RX 任务不等命令执行完就继续解析，负载会被当 AT 行吃掉。`submit()` 在把行投递后
   阻塞等待命令完成（30 s 上限），保证状态切到 RAW 之后才看下一个字节。代价是慢命令
   （CWJAP）期间不排空 UART —— 主机此时本来就在等响应，这个取舍写在代码注释里。

3. **凭据只有一个归属**。`CONFIG_ESP_WIFI_NVS_ENABLED=n` + `WIFI_STORAGE_RAM`，
   SSID/密码只存在 `cfg_store`（NVS 命名空间 `atcfg`）。否则 `AT+RESTORE` 只擦掉一份，
   另一份会让模组继续报一个连不上的 SSID。

---

## 4. 编译 / 烧录 / 看日志

```bash
# Git Bash（推荐，脚本自带 IDF 环境，MSYS 路径坑已处理）
source tools/env.sh
python tools/idf_launcher.py build          # 或 ./build_oneclick.bat（Windows cmd）

# Windows cmd / 双击
build_oneclick.bat            # 增量编译，输出镜像到 build_log.txt
build_oneclick.bat clean      # 全清重编
flash.bat                     # 自动找 CH343P 端口烧录（USB1）
flash.bat COM21               # 指定端口
monitor.bat                   # 打开 USB2 上的 console（Ctrl+] 退出）
```

`build_oneclick.bat` 这个名字是仓库 `build_all.bat` 的收录条件，不要改。
`.bat` 全部纯 ASCII、每条退出路径都 `PAUSE`（设 `BAT_NOPAUSE=1` 可跳过，供自动化用）。
`idf.py` 通过 `tools/idf_task.py` 调用：flash 自动选 CH343P、monitor 自动选原生 USB，
选错端口在这一层就是硬错误，不会出现「端口为空照样 exit 0」。

---

## 5. 三板斧上手

接 USB1（CH343P），115200 8N1，**回车用 `\r\n`**：

```
AT                          → OK                     链路检查
AT+CWMODE=1                 → OK                     STA 模式
AT+CWJAP="ssid","pass"      → WIFI CONNECTED
                              WIFI GOT IP
                              OK                     最长等 15 s
AT+CIPSTART="TCP","1.2.3.4",80
                            → CONNECT
                              OK
AT+CIPSEND=5                → >                     （先收到 '>' 再发 5 字节）
  hello                     → SEND OK
AT+CIPCLOSE                 → OK
```

透传（当成一根「无线串口线」用）：

```
AT+CIPMUX=0
AT+CIPMODE=1
AT+CIPSTART="TCP","1.2.3.4",9000
AT+CIPSEND                 → OK 和 '>'，之后所有字节直接进 socket
  ...任意数据...
+++                        → （前后各 ≥20 ms 静默）OK，回到 AT 模式
```

完整命令表、每个命令的精确响应格式、与 ESP-AT 的差异，见 **[doc/at_commands.md](doc/at_commands.md)**。

---

## 6. 配置持久化

`AT+CWJAP`、`AT+CWSAP`、`AT+CWMODE`、`AT+CIPMUX`、`AT+UART_DEF` 会写 NVS，掉电保留。
复位后若 `autoconn=1` 且存过 SSID，会在打印 `ready` **之后**自动重连
（`at_wifi_boot_done()`，避免 `WIFI CONNECTED` 抢在启动横幅前面误导主机）。

恢复出厂：`AT+RESTORE`，或长按 BOOT 键 3 s（红灯快闪 6 次后重启）。

---

## 7. 真机验证结果

`python tools/verify_at.py`（默认 A+B+C；`--phase a` 只跑协议层，约 8 s）：

| 阶段 | 覆盖内容 | 结果 |
|------|----------|------|
| A | `ready` 横幅、裸 `AT`、`ATE0` 回显、`+GMR`、`+CWMODE?`、`+CIPSTAMAC?`、`+UART_CUR?`、未知命令 ERROR、超长行 ERROR 后仍可用、`CIPSEND` 上限拒绝、`CWLAP` 扫描、`CWMODE=2`/`CWSAP`/`CIPAP?`、`CIPMUX`/`CIPSERVER`/`CIPDINFO`、`CIPSTATUS` | 22 PASS |
| B | PC 接入模组 SoftAP（`192.168.4.2`）→ TCP 客户端连 `CIPSERVER 3333`；`+IPD` 带 `CIPDINFO` 的 peer 地址；`CIPSEND` 的 `>` 提示与 `SEND OK`；下游负载字节一致；第二个客户端接入；`CIPSEND=0` 向所有客户端广播；8 KB 下游吞吐；4 KB 上游按 `+IPD` 重组校验；对端断开触发 `0,CLOSED` | 13 PASS |
| C | `CIPMODE=1` 前置条件；UDP 链路；进入透传；透传中 `AT` 被当数据转发；`A+++B` 粘在新数据里不逃逸；前后静默的 `+++` 正常逃逸并回 `OK` | 8 PASS |
| C（可选） | 模组作 TCP 客户端 + 双向透传 + 8 KB 吞吐 | **SKIP**：本机 Windows 防火墙 `BlockInbound`，且无管理员权限加放通规则（见下） |

实测数字：

| 指标 | 值 |
|------|-----|
| 下游吞吐（8 KB，1 KB/包 `AT+CIPSEND`） | 8192 B / 1.49~1.56 s = **5.1~5.4 kB/s**，约 115200 线速的 **46~48%**（其余是 AT 帧开销与每包往返） |
| 上游完整性（4 KB） | 4096/4096 字节按 `+IPD` 头长度重组一致 |
| `CWLAP` 扫描 | 6 个 AP，约 2.6 s |
| 运行时改波特率 | `AT+UART_CUR=921600` → 921600 下 `AT` 正常 → 改回 115200 正常 |

### 需要你手动补的两项

1. **STA 成功路径**（`AT+CWJAP` 连真实 AP）。本机受限：无线网卡「承载网络不可用」，
   而模组**无法连接自己开的 SoftAP**（实测断开原因 201 = AP not found，STA 扫描看不到自己的信标）。
   有真实 AP 时一条命令即可补齐，会验 `WIFI CONNECTED / WIFI GOT IP`、`+CWJAP?`、`+CIPSTA?`、
   `CIPSTATUS`、`AT+PING`：

   ```bash
   python tools/verify_at.py --sta "你的SSID,你的密码"
   ```
   （密码只走命令行参数，不落盘、不写日志。）

   `CWJAP` 的**失败路径**已验证：错误密码/不存在的 AP → `FAIL` + `ERROR`，且不影响后续命令。

2. **模组作 TCP 客户端 + 双向吞吐**。被 Windows 防火墙 `BlockInbound` 挡住（当前账户无管理员权限）。
   以管理员身份放通 6112 端口后重跑即可：

   ```powershell
   New-NetFirewallRule -DisplayName "AT-VERIFY" -Direction Inbound -Protocol TCP -LocalPort 6112 -Action Allow
   python tools/verify_at.py --phase c
   ```

   > 注：透传状态机本身已用 UDP 链路验证（UDP 无握手，不受入站拦截影响）；
   > 下游/上游的实际负载收发已由阶段 B 覆盖（走的是同一套 `net_send` / `+IPD` 路径）。

---

## 8. 已知限制与未实现

| 项 | 状态 | 说明 |
|----|------|------|
| TLS / SSL（`CIPSTART="SSL"`） | ❌ | 返回 `ERROR`。要 mbedTLS + 每条链路的证书状态，不是这一版的范围 |
| `AT+CIPSTA=<ip>,...` 静态 IP | ❌ | 只支持查询。设置需要 dhcpc 停/启，命令中途可能把接口留在半死状态 |
| `AT+CIPSERVER` 与 `CIPMUX=0` | ❌ | 按 ESP-AT 规则要求 `CIPMUX=1`，链路 id 0 固定留给服务器 |
| `+DIST_STA_IP` URC | ❌ | 未实现（拿不到「哪个 MAC 刚拿到哪个 IP」的可靠映射）；请用 `AT+CWLIF` 查 MAC↔IP |
| 硬件流控（RTS/CTS） | ❌ | 本核心板 CH343P 的 CTS/RTS **没有接到 ESP32**，`AT+UART` 带非 0 流控会返回 `ERROR` 而不是假装支持 |
| `AT+CIPRECVLEN` / 被动接收模式 | ❌ | 未实现 |
| SPI 从机主机口 | 🚧 | 抽象层已留好（`host_port` + `at_core` 纯字节接口），本轮未实现 |
| 断电后 WiFi 连接 | ✅ | 已实现（NVS + autoconn，退避 2 s→4 s→…→60 s，成功即复位退避） |

---

## 9. 关键取舍（写给未来的自己）

* **`CONFIG_ESP_PHY_ENABLE_USB=y`**：S3 上 USB PHY 会略微拉低 WiFi 性能，但关掉它
  USB-Serial-JTAG console 就没了。「桥接你整个网络的模组没有日志」比几个百分点的射频性能更糟。
* **`esp_wifi_set_ps(WIFI_PS_NONE)`**：modem sleep 会给每个数据突发加 100 ms 以上延迟，
  主机只会觉得「这个网络很慢」，不会想到是省电策略。
* **不迷信「命令成功」**：`SEND OK` 曾经在广播到服务器客户端时恒为 `SEND FAIL`，
  原因是 `net_send()` 在 fan-out 分支把成功返回成 `0`，而调用方拿它和 `len` 比较。
  数据其实发出去了 —— 只有真机回归能抓到这种「功能对、状态错」的 bug。
* **静默退出透传是 bug**：桥接失败时原来不吭声，主机继续往一个不再转发的通道里打字，
  第一个异常现象是「AT 命令被当数据」。现在会明确回 `SEND FAIL`。
