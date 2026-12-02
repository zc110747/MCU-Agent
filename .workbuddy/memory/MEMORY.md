# MCU-Agent 项目长期约定

## 双工具链（CMake/GCC + Keil MDK-ARM）源集铁律

所有 STM32 工程同时维护 `CMakeLists.txt`（arm-none-eabi-gcc）与 `MDK-ARM/*.uvprojx`（ARMCLANG），
两侧源集**必须严格对齐**。三条硬约束：

1. **禁止把 `syscalls.c` 加入 uvprojx**
   - `Core/Src/syscalls.c` 是 GCC/newlib 专用垫片（`_sbrk`/`_write`/`__io_putchar`），引用 `<sys/stat.h>`。
   - ARMCLANG 自带堆管理 → 加入必报 `_sbrk 未定义` / POSIX 头找不到。
   - **GCC 侧保留，Keil 侧排除；不改写该文件本身。**

2. **必须保留 `MDK-ARM/mdk_target.c`（绝不能删）**
   - 提供 ARMCLANG 半主机抑制：`__use_no_semihosting` / `__ARM_use_no_argv`
     + `FILE __stdout` + `_sys_exit` + `_ttywrch`。
   - 删掉后编译链接**可能照过**（无裸 printf 时符号被 `--gc-sections` 丢弃），
     但一旦出现 `printf`/`scanf`/`fopen` → 链入半主机 → 运行到 `_sys_open`/`_sys_write` 执行 **`BKPT`** 死机。
     **延迟暴露，极易误删。**
   - `bsp_log.c` **不能替代**它（bsp_log 的应用层 `_write()` 重定向被
     `#if defined(__GNUC__) && !defined(__ARMCC_VERSION)` 守卫挡住，MDK 侧走不到）。
   - 两者方向相反（一个必须排除、一个必须保留），是本项目最容易搞错的一对。

3. **HAL 库按需引入，禁止整包导入**
   - 反查：`grep -rhoE "\bHAL_[A-Za-z0-9_]+\(" app bsp Core | sed -E 's/HAL_([A-Za-z0-9]+)_.*/\1/' | sort -u`
   - 模块→文件特例：`UART`/`USART` → `stm32h7xx_hal_uart.c`（同一文件）；
     `RCC`/`FLASH`/`DMA`/`TIM`/`PWR` 必带 `_ex.c`。
   - 任何工程必备 4 基础件：`hal.c` `hal_cortex.c` `hal_rcc.c` `hal_rcc_ex.c`，再加 `hal_gpio.c`。
   - `stm32h7xx_hal_msp.c` / `stm32h7xx_it.c` 属用户 `Core/Src`，不算 HAL 模块。
   - 验收红线：HAL 入组 `.c` 应为个位数~十几个（非目录全量 ~80+）；CMake 与 Keil 文件数相等。
   - 引入新外设时必须两侧同步补，否则 `undefined reference to HAL_XXX_Init`。

## 日志方案：`bsp/bsp_log.c` 单文件范式

- 一份源码同时供 GCC 与 MDK 使用；`_write()` 重定向用
  `#if defined(__GNUC__) && !defined(__ARMCC_VERSION)` 守卫。
- `PRINT_LOG(level, fmt, ...)` 是**三参**形式（2026-11-30 起）：宏体
  `print_log((LOG_LEVEL)level, fmt, ##__VA_ARGS__);` —— **自带尾分号**，
  只能当语句用，禁止塞进无花括号 `if/else` 的 body。旧的
  `logger.h` 是四参 `PRINT_LOG(LEVEL, tick, fmt, ...)`。
- 等级：`LOG_TRACE<LOG_DEBUG<LOG_INFO<LOG_WARN<LOG_ERROR<LOG_FATAL`，
  系统等级 `g_log_level` 默认 `LOG_INFO`，`log_set_level()` 运行时改；
  判据是 `level >= 系统等级`（不是 `>`）。`printf_log()` **不过滤**，
  留给必须无条件输出的场合（010 的 SWD RAM 镜像、004/010 的 assert 打印）。
- 调用点分派口径：失败分支 `LOG_ERROR`、不断输出会被当静默故障的
  致命/停机分支与调试指令回复 `LOG_FATAL`、其余 `LOG_INFO`。
  源码自带 `[E]/[W]/[I]` 前缀的工程（004/005）按前缀机械映射。
- API：`bsp_log_init()` / `bsp_log_write()` / `printf_log()` / `vprintf_log()` /
  `print_log()` / `vprint_log()` / `log_set_level()` / `log_get_level()` /
  `log_uart_tx_irq()`。TX 环形缓冲 1024 B。
- **环形缓冲必须整条原子写入，不能写半条**：`while (len < 剩余)` 式的按字节
  截断会让被砍断的行尾与下一条行首直接相邻（`[CTF ]` 被切剩 `[` +
  `[BOOT]` → 显示成 `[[[BOOT]`，看着像数据损坏而非丢日志）。
  判据：`len > SIZE - n` 时整条丢弃。突发 >1 KB 的工程（003 的 CTF 探针）
  环要放大到 4096。
- **临界区只关 UART_IT_TXE 不够**：已 pending 的 IRQ 照样会进 ISR，
  索引读改写会被打断。要 `__get_PRIMASK()` + `__disable_irq()` + 条件
  `__enable_irq()`。
- **日志格式串自己必须带 `\r\n`**，宏不加换行。006 十五条全漏 → 真机整段糊成
  一行（旧接口时代就漏，不是加等级引入）。新增调用点先查这条。
- **移植 bsp_log 先看工程里有没有 `huart1`**：有 CubeMX 句柄（011/003/004）
  就用依赖外部 `huart1` 的版本，并在 `MX_USART1_UART_Init()` 之后调
  `log_uart_init()`；没有（001/014/002）就用自包含版，在 `bsp_log_init()`
  里自己配 GPIO + USART1。两种都要在 `stm32h7xx_it.c` 里补
  `USART1_IRQHandler() { log_uart_tx_irq(); }`，否则缓冲满了只能发出首字节。
- 删掉定义外设 handle 的文件（如 `drv_uart.c` 定义 `huart1`）时，
  **必须把 handle 定义搬到 `main.c`**，否则链接期才报 `undefined reference to huart1`。

## 真机验证（COM19 = ST-Link VCP = USART1）

- 烧录：`openocd -f interface/stlink.cfg -f target/stm32h7x.cfg
  -c "program <elf 正斜杠路径> verify" -c "reset run" -c "exit"`。
  ⚠️ `program` 的子参数没有 `run`，写成 `program X verify reset run exit` 会报
  `Invalid command argument`；要 run 必须单独一条 `-c "reset run"`。
- 抓日志**必须先开串口再烧**（pyserial 打开 COM19 后调 openocd），否则复位
  banner 已经发完。115200 8N1，ST-Link VCP 不占用 SWD。
- **烧录会把 USB 控制器搞死（偶发）**：烧完卡在 `dwc2 reset_core()`、
  `tusb_init()` 不返回 → 断电重上电就好，**不是固件 bug，也不是"线没插"**。
  判据：同固件断电前后表现不同；`reset_config` 回显 `none separate` 说明
  `reset run` 走 SYSRESETREQ，不复位 USB PHY；本板 SWD 没接 NRST，
  硬件复位替代不了断电。写报告前先问一句"断电了吗"。
- 用 `git status` 确认没有把一次性抓包脚本提交进仓库（脚本含本机绝对路径）。
- **`.gitignore` 的 `*.BAT` 会吞掉 `build_oneclick.bat`**：Windows 上 ignore 匹配
  不分大小写，从未 add 过的构建脚本一律被忽略（012/015/103 曾整份缺失）。
  新增工程后必须 `git ls-files <proj>/build_oneclick.bat` 确认真的进了索引。
- **跑 .bat 要用 `timeout -k 5 <秒> cmd //c xxx.bat` 包一层**：MSYS 下
  `< /dev/null` 挡不住 `pause`，会挂到工具超时；成功判据各工程不统一
  （`Build succeeded` / `BUILD OK` / `[OK] ... finished` / `SUCCESS`），
  rc==0 也可能只是 cmd 空跑，要 rc + 输出 + 关键字一起看。

## Keil 构建验证

- `UV4.exe -b -j0 <完整路径>\xxx.uvprojx -t <target> -o build_log.htm`；exit 0 = 成功。
  ⚠️ **uvprojx 路径参数绝不能漏**：不传工程文件时 UV4 静默挂起（无 log、无 .o、
  无报错，弹工程选择框等输入），构建永不结束（2026-09-30 在 004 实测两次踩坑）。
  挂起判据：进程存在但 build_log.htm 迟迟不生成 + Objects 目录时间戳不动 →
  `taskkill //PID <pid> //F` 后带全路径重跑。
- uvprojx 与 uvoptx 的 `<GroupName>` 必须**两侧同步改**；只改一侧 UV4 构建可能异常。
- ⚠️ **先确认 target 名再传 `-t`**：`grep "<TargetName>"`。008 的两个 target 叫
  `Debug` / `Release`（不是 `stm32h743`），传错名字时 UV4 返回 **exit 3**
  但仍构建当前激活 target，build_log 里照样是 `0 Error(s)` ——
  只看日志会以为成功，只看退出码会以为失败。判据：名字对 + exit 0 + 日志末行 0/0。
- 成败以 build_log.htm 末行 `0 Error(s), 0 Warning(s)` 为准（stdout 不一定回显）。
- **半主机看符号表，不要数 BKPT**：`fromelf --text -s` 里有没有
  `_sys_open/_sys_write/_sys_read` 才是判据。TinyUSB 工程常态带几十个
  `BKPT`（`TU_ASSERT`），数它必然误判。
- **工程目录改过名 → 两套构建都要查**：① `build/*/CMakeCache.txt` 记着旧源码
  路径，configure 直接报 "current CMakeCache.txt directory ... is different"，
  删掉 build 子目录重配即可；② `uvprojx` 可能是从别的工程复制来的残留
  （012 里装的是 010 bootloader 的源集与 `.sct`），先核对 `<FilePath>` 里的
  文件是否真实存在，再谈编译错误。
- **"GCC 能过" ≠ "ARMCLANG 能过"**：GCC 的 `-ffunction-sections + --gc-sections`
  会把没人调用的 HAL 函数整段丢掉，未定义引用随之消失；armlink 的 unused-section
  消除力度不同，会报 `L6218E: Undefined symbol`（015 就是漏了 `hal_dma.c`
  → `HAL_DMA_Start_IT`）。按需引入的 HAL 清单要**两侧各建一次**才算验过。
- **改 uvprojx 的源集要连 uvoptx 一起改**，且注意 uvprojx 里每个 target
  各有一份 `<Groups>`（014 就是 Debug/Release 两份），只改第一处会漏。
- 014 的 target 名是 `debug`/`release`（小写），008 是 `Debug`/`Release`，
  其余多为 `stm32h743` —— 传错时 exit 3 且**不生成日志文件**。
- 004 工程 GCC 构建必须走 CMakePresets：`cmake --preset release` + `cmake --build --preset release`
  （直接 `cmake -S . -B build` 不会加载 arm-none-eabi 工具链，误用宿主 cc.exe 报 -mthumb 不识别）。

## Skills 库（全局 `~/.workbuddy/skills/` ⇄ `E:\cnb\git\EmbedSkills`）

- **唯一权威副本 = 全局目录**；EmbedSkills 是它的逐字节 git 镜像。各工程**直接**用全局 skills，
  不再在工程内维护 `.workbuddy/skills/`（历史遗留的两份已于 2026-11-01 删除）。
- 同步只在 EmbedSkills 侧跑 `./sync_skills.sh`：默认全局→镜像，`--check` 判漂移，
  `--restore` 反向恢复（**换机/灾后**用），`--prune` 清残留。纳管清单是自动发现的，不要写死白名单。
- **动手前先 `--check`**：若报漂移，先确认方向（镜像新还是全局新）。
  踩过：镜像里已提交的更新在全局是旧版，直接 sync 会把它们覆盖回去。
- **镜像仓库必须显式声明行尾**：已加 `.gitattributes` → `* text=auto eol=lf`。
  依赖 `core.autocrlf=true` 的隐式转换会让 checkout 后 `diff -rq` 报全库漂移。
- **skill 内容不带具体项目信息**：不写工程目录名、板卡产品名、本机路径；
  平台限定只到芯片系列/外设/工具链这一层。判据必须可写"满足 X 则 Y"，禁止故事体。
- **正文只留判据**：`SKILL.md` ≤150 行（目标 60~120），完整代码/配置/长推导进 `references/`；
  `description` ≤150 字符且含触发词。改完用脚本校验，别靠目测。
- **一个知识点只有一个归属**：跨 skill 重复的内容收敛到唯一主副本，其余位置只写一行引用。
- **下沉按「换项目还成不成立」切，不按篇幅切**：正文留根因顺序/阈值数字/反模式/决策规则；
  完整偏移表、结构体、实现代码、实测数值块进 refs。两条硬判据：
  ① **全文论证所挂的锚不能搬**（被各节引用的不变量/编号，搬走就没有指代对象）；
  ② **逐字重复的段落是删除改指针，不是搬家**（把重复内容搬进 refs 等于把重复又存了一份）。
- **下沉后必须验内容完整性**：`git diff -- <skill>/SKILL.md` 取被删行 → 在新 SKILL + 全部 refs
  反查（先整行、再切 ≥10 字片段）。假阳性只来自换行重排与「措辞被改得更精确」，
  判据是片段级匹配得上，不是行还在原位。
- **跨 skill 引用必须带 skill 名前缀**（`other-skill/references/x.md`），
  否则「同目录引用」检测会把它报成悬空。
