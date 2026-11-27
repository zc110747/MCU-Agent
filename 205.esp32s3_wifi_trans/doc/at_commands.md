# AT 命令手册（ESP32-S3 串口转 WiFi 模块）

**通道**：UART0 `GPIO43(TX)/GPIO44(RX)`，默认 **115200 8N1**，无硬件流控。
**行结束符**：`\r\n` 或 `\r` 或 `\n` 均可（模块只把 `\r`/`\n` 当结束）。
**单行上限**：512 字节，超出丢弃并回 `ERROR`，随后自动重新同步。
**回显**：默认开启（`ATE1`）。响应一律以 `\r\n` 开头、以 `\r\n` 结尾，例如 `\r\nOK\r\n`。
**字符串参数**：需要用双引号包起来，例如 `AT+CWJAP="ssid","pass"`；内部含逗号不需要转义。

响应约定：

* `OK` / `ERROR` / `busy p...` —— 每条命令必有一个终止符
* `+XXX:...` —— 查询结果行，在终止符之前
* 不带 `+` 的大写行（`WIFI CONNECTED`、`CONNECT`、`CLOSED`、`WIFI DISCONNECT`）是 URC 或连接状态行
* `+IPD,...` 是数据 URC，其后的负载长度由头部精确给出，**不能按行解析**

---

## 0. 速查

| 分类 | 命令 |
|------|------|
| 基础 | `AT` `ATE0` `ATE1` `AT+HELP` `AT+RST` `AT+RESTORE` `AT+GMR` `AT+SYSRAM` |
| 串口 | `AT+UART_CUR` `AT+UART_DEF` |
| WiFi | `AT+CWMODE` `AT+CWJAP` `AT+CWQAP` `AT+CWLAP` `AT+CWSAP` `AT+CWLIF` `AT+CWAUTOCONN` |
| 地址 | `AT+CIPSTAMAC` `AT+CIPAPMAC` `AT+CIPSTA` `AT+CIPAP` |
| 诊断 | `AT+PING` `AT+CIPSTATUS` |
| TCP/UDP | `AT+CIPMUX` `AT+CIPMODE` `AT+CIPSTART` `AT+CIPSEND` `AT+CIPCLOSE` `AT+CIPSERVER` `AT+CIPSTO` `AT+CIPDINFO` |

`AT+HELP` 会按注册表打印全部命令与一行说明。

---

## 1. 基础

### `AT`
链路检查。`OK`

### `ATE0` / `ATE1`
关 / 开回显。`OK`。默认开启。

### `AT+GMR`
```
AT version:0.1.0
SDK version:v6.1
compile time:Nov 27 2026 09:27:45
board:ESP32-S3 dual-usb serial-to-wifi module

OK
```

### `AT+RST`
先回 `OK`，排空 UART 后重启。重启完成后打 `\r\nready\r\n`。
主机应以 **`ready`** 作为「模组可用」的唯一判据。

### `AT+RESTORE`
回 `OK` → 整片 NVS 擦除 → 重启，恢复出厂配置（默认 115200、STA 模式、无 SSID）。

### `AT+SYSRAM` / `AT+SYSRAM?`
```
+SYSRAM: internal=213456, internal_min=198000

OK
```
只统计**内部 SRAM**（不含 8 MB PSRAM）。

---

## 2. 串口

### `AT+UART_CUR=<baud>,<databits>,<stopbits>,<parity>[,<flow>]`
立即生效，不保存。`AT+UART_CUR?` 查询。

* `baud` 1200–5000000，`databits` 5–8，`stopbits` 1/2，`parity` 0=无 1=奇 2=偶
* `flow` **必须为 0**：本核心板 CH343P 的 CTS/RTS 没有接到 ESP32（只有 DTR/RTS 接了，
  用来驱动自动下载三极管），请求非 0 流控会返回 `ERROR` 而不是假装支持
* 响应以**新波特率**发出。命令生效即刻，主机应在发出后立即切换自己的串口设置

### `AT+UART_DEF=...`
同上，但写入 NVS，掉电保留。

---

## 3. WiFi

### `AT+CWMODE=<1|2|3>` / `AT+CWMODE?`
1 = STA，2 = SoftAP，3 = STA+AP。查询回 `+CWMODE:<n>`。
切换模式会拆掉不再存在的链路；模式写入 NVS。

### `AT+CWJAP="ssid","pass"`
连接 AP，最长等待 **15 s**：
```
WIFI CONNECTED
WIFI GOT IP

OK
```
失败：
```
FAIL
ERROR
```
说明：

* SSID 写入 NVS；`pass` 留空（`AT+CWJAP="ssid",""`）表示开放网络
* 命令执行期间不重发 `WIFI CONNECTED` 类 URC（由命令自己按顺序输出，保证 `OK` 在最后）
* 失败后不会立刻无限重试：断线重连走 `CWAUTOCONN` 的退避（2 s→4 s→…→60 s，成功即复位）

### `AT+CWJAP?`
```
+CWJAP:"ssid","bssid",<channel>,<rssi>

OK
```
未连接 → `ERROR`。

### `AT+CWQAP`
断开并停止自动重连。`OK`。

### `AT+CWLAP`
阻塞扫描（约 2–3 s），每个 AP 一行：
```
+CWLAP:(<ecn>,"<ssid>",<rssi>,"<bssid>",<channel>)
...
OK
```
`ecn`：0 OPEN / 1 WEP / 2 WPA_PSK / 3 WPA2_PSK / 4 WPA_WPA2_PSK / 5 WPA2_ENTERPRISE /
6 WPA3_PSK / 7 WPA2_WPA3_PSK / 9 未知。

* `CWMODE=2`（仅 AP）时无 STA 接口，返回 `ERROR`
* 已连接时扫描会让 STA 掉线，之后由退避重连拉回（日志会警告）

### `AT+CWSAP="ssid","pass",<ch>,<ecn>[,<maxconn>][,<hidden>]`
配置 SoftAP。要求 `CWMODE` 为 2 或 3，否则 `ERROR`（不偷偷改模式，以免踢掉主机正在用的 STA 连接）。
`ecn` 非 0 时 `pass` 至少 8 字符，否则 `ERROR`。查询 `AT+CWSAP?`。

### `AT+CWLIF`
SoftAP 下已连客户端，MAC 与 DHCP 分配到的 IP 一起给出：
```
+CWLIF:aa:bb:cc:dd:ee:ff,192.168.4.2

OK
```
（链路层信息在 station list，IP 在 DHCP 租约表，两处都要查。）

### `AT+CWAUTOCONN=<0|1>` / `?`
掉线自动重连开关。退避 2 s 起、每次失败翻倍、上限 60 s，拿到 IP 后复位。

---

## 4. 地址

| 命令 | 响应 |
|------|------|
| `AT+CIPSTAMAC?` | `+CIPSTAMAC:"44:1b:f6:ff:a1:18"` |
| `AT+CIPAPMAC?` | `+CIPAPMAC:"..."` |
| `AT+CIPSTA?` | `+CIPSTA:ip:"x.x.x.x",gateway:"...",netmask:"..."` |
| `AT+CIPAP?` | `+CIPAP:ip:"192.168.4.1",gateway:"...",netmask:"..."` |

`AT+CIPSTA=<ip>,<gw>,<mask>` **未实现**（返回 `ERROR`）：静态地址需要 dhcpc 停/启，
命令中途失败会把接口留在半死状态。需要固定地址请用路由器上的 DHCP 保留。

---

## 5. 诊断

### `AT+PING="<host>"[,<count>]`
`count` 默认 4（1–20），间隔 500 ms，单次超时 2000 ms。
```
+PING:4/4,avg=23ms

OK
```
无应答 → `+PING:0/4,avg=0ms` + `ERROR`；域名解析失败 → `+PING:DNS FAIL` + `ERROR`。

> 与 ESP-AT 差异：ESP-AT 输出 `+PING:<单次耗时>`，本固件输出「应答数/请求数 + 平均耗时」，
> 信息量更大但格式不同，解析脚本需相应调整。

### `AT+CIPSTATUS`
```
STATUS:<n>
+CIPSTATUS:<id>,"<TCP|UDP>","<remote ip>",<remote port>,<tetype>

OK
```
`STATUS`：**2** = 有 IP 但无链路；**3** = 至少一条链路（或 CIPSERVER 已监听）；
**4** = 没有 IP。
`tetype`：0 = 本机作客户端，1 = CIPSERVER 接入的客户端。

---

## 6. TCP / UDP

### `AT+CIPMUX=<0|1>` / `?`
0 = 单连接，1 = 多连接（最多 5 条，id 0–4）。已有链路时切换返回 `ERROR`。

### `AT+CIPMODE=<0|1>` / `?`
1 = 透传模式（仅 `CIPMUX=0` 可用）。`CIPMUX=1` 下设置 1 返回 `ERROR`。

### `AT+CIPSTART=`
* `CIPMUX=0`：`AT+CIPSTART="TCP","host",<port>`
* `CIPMUX=1`：`AT+CIPSTART=<id>,"TCP","host",<port>`

成功：
```
CONNECT            （mux=1 时为 <id>,CONNECT）

OK
```
失败响应（终止符都是 `ERROR`）：

| 情况 | 行 |
|------|-----|
| 该 id 已有链路 | `ALREADY CONNECTED` |
| 域名解析失败 | `DNS Fail` |
| 建连超时/被拒（10 s） | `CONNECT FAIL` |
| `CIPSTART="SSL"` 等未实现协议 | `ERROR`（日志说明） |

`CIPSERVER` 运行时 id 0 归服务器，`CIPSTART=0,...` 返回 `ERROR`。

### `AT+CIPSEND=<len>` / `AT+CIPSEND=<id>,<len>`
发 `\r\n> `，随后**必须**恰好发 `<len>` 字节（二进制安全），然后：

* 全部送达：`SEND OK`
* 任一目标失败：`SEND FAIL`
* `len` 为 0 或超 8192：`ERROR`（不发提示符）

服务器模式下 `<id>=0` 表示**向所有已接入客户端广播**。
若 20 s 内没凑够字节，模块放弃并回 `ERROR`。

### `AT+CIPSEND`（无参数，透传入口）
前置条件：`CIPMUX=0` 且 `CIPMODE=1` 且已有链路。输出：
```
OK
>
```
之后主机的所有字节直接进 socket，不再解析 AT。

**退出**：发送 `+++`，要求它**前面有 ≥20 ms 静默**、**后面也有 ≥20 ms 静默**。
满足则回 `\r\nOK\r\n` 回到 AT 模式。
三处细节：

* 紧贴数据的 `+++`（如 `A+++B`）是负载，不会逃逸
* 若桥接失败（对端已断、socket 报错），模块会**主动退出并回 `SEND FAIL`**，
  不会把主机丢在一个「看起来还在转发」的通道里
* 四个连续 `+` 不算逃逸序列，按数据处理

### `AT+CIPCLOSE[=<id>]`
关闭链路。单连接不带参数。服务器模式下 `CIPCLOSE=0` 关闭全部接入客户端、保留监听。`OK`。

### `AT+CIPSERVER=<0|1>[,<port>[,<maxconn>]]`
0 = 停止；1 = 在 `<port>` 上监听，`maxconn` 默认 4（上限 4）。

* 要求 `CIPMUX=1`，否则 `ERROR`
* 重复下发同一端口是幂等的（返回 `OK`），便于主机超时重试
* 接入的客户端统一报告为链路 id 0，`AT+CIPSEND=0,<len>` 广播给所有客户端
* 接入时不发 URC（与 ESP-AT 一致），主机从 `+IPD` 的 peer 字段（`CIPDINFO=1`）知道来源

### `AT+CIPSTO=<0-7200>` / `?`
链路空闲超时（秒），默认 0 = 不超时。超时关闭并上报 `CLOSED`。

### `AT+CIPDINFO=<0|1>` / `?`
1 = 在 `+IPD` 头里附带对端地址端口。

---

## 7. URC（主动上报）

| URC | 触发 |
|-----|------|
| `WIFI CONNECTED` | STA 关联成功（拿到 IP 前） |
| `WIFI GOT IP` | STA 拿到 IP |
| `WIFI DISCONNECT` | STA 掉线 |
| `+STA_CONNECTED:"<mac>"` | 有客户端接入 SoftAP |
| `+STA_DISCONNECTED:"<mac>","<reason>"` | 客户端离开 SoftAP |
| `+IPD,...` | 收到数据（格式见下） |
| `CLOSED` / `<id>,CLOSED` | 对端关闭、超时、或 socket 出错 |

`+IPD` 四种形态：

```
CIPMUX=0, CIPDINFO=0:  +IPD,<len>:<payload>
CIPMUX=0, CIPDINFO=1:  +IPD,<len>,<ip>,<port>:<payload>
CIPMUX=1, CIPDINFO=0:  +IPD,<id>,<len>:<payload>
CIPMUX=1, CIPDINFO=1:  +IPD,<id>,<len>,<ip>,<port>:<payload>
```

头之后**紧接** `<len>` 字节负载，负载后**没有**额外 `\r\n`。主机必须按长度读取，不能按行。

---

## 8. 与 ESP-AT 的差异 / 未实现

**格式差异（会影响解析）**

| 项 | 本固件 | ESP-AT |
|----|--------|--------|
| `CIPSEND` 提示符 | `\r\n> ` （带前置换行） | `> ` |
| 退出透传 | 固定回 `\r\nOK\r\n` | 文档未强制 |
| `AT+PING` 输出 | `+PING:<应答>/<请求>,avg=<ms>ms` | `+PING:<单次耗时>` |
| `AT+CIPSTATUS` 的 `STATUS` | 2/3/4 见 §5 | 数值含义不同（含 1/5） |
| `AT+SYSRAM` | 内部 SRAM 用量 | 打印多行堆信息 |

**未实现（返回 `ERROR`）**

* `CIPSTART="SSL"` / TLS 相关全部命令（`CIPSSLCFG`、`CIPSSLSIZE`…）
* `AT+CIPSTA=<ip>,<gw>,<mask>` 设置静态地址（查询可用）
* `AT+CIPRECVLEN`、`CIPRECVMODE` 被动接收
* `+DIST_STA_IP` URC（用 `AT+CWLIF` 代替）
* `AT+CIPAP` 设置（仅查询）、`AT+CWDHCP`、`AT+MDNS`、`AT+SLEEP`、`AT+CSYSWDT` 等

**行为差异**

* `AT+CWJAP` 失败后不会立即无限重试，交给 `CWAUTOCONN` 退避（避免 30 次/分钟的无效信标扫描）
* `AT+CWLAP` 在 `CWMODE=2` 下直接 `ERROR`（没有 STA 接口）
* 硬件流控不支持（本板未连 CTS/RTS），非 0 `flow` 参数直接 `ERROR`
