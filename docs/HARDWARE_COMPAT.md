# 当前硬件（PCB3_3）限制与固件妥协

> 这份文档是交叉审查的**必读项**。当前板上很多"看起来像 bug"的行为，实际是硬件设计限制下
> 固件唯一能做的选择。改动前先看这里，别把妥协当成缺陷去"修"。
>
> 编译配置（当前板）：`CONFIG_LB_REV_NEW=n`、`CONFIG_LB_STRINGS_PER_CHIP=3`、
> `CONFIG_LB_WS2812_ENABLE=y`、`CONFIG_LB_BOOT_SELFTEST=n`。
> `CONFIG_LB_REV_NEW` 是给后续硬件版本预留的；**当前板必须保持 n**。

## 速查表

| 硬件事实 | 直接后果 | 固件的妥协 / 补偿 | 主要位置 |
|---|---|---|---|
| TPS92390 的 **EN 硬接 VDD33**，不由 MCU 控制 | 软件无法真正关断驱动；无法用 EN 清 `ALL_LED_FAULT` 锁存；无法软件复位驱动 | 安全门禁只是"把 DISPLAY_BRT 写 0"的软件门；`ARM_OK` 仅表示软件允许输出；`重新检测灯串` 直接返回不支持；锁存/STUCK 只报告并提示断电 | `safety_sm.c`, `safety_sm.h`, `lightbar_out.c`, `web_ui.c`, `board_pins.h` |
| TPS92390 **INT 未接 MCU** | 没有硬件故障中断 | 监视任务 1 Hz 轮询寄存器；故障最多延迟约 1 s 发现；状态灯跟着轮询结果 | `safety_sm.c: monitor_task` |
| CH224K 的 **CFG 悬空**、**PG 未接 MCU** | PD 档位靠默认值（实测恰好 20 V），MCU 无法确认协商是否成功 | 固件按 20 V 供电假设运行，不校验 PG；不依赖 PD 握手做逻辑判断 | 无对应代码（仅 `board_pins.h` 预留宏） |
| **UVLO（pin 18）悬空** | 输入欠压保护失效，`VINUVLO` 位永远不会置位 | 固件仍按手册把 `VINUVLO` 当严重故障；但当前板不会触发，等效保护缺失 | `safety_sm.c` 的 `SUPPLY_CRIT` |
| 两颗驱动共用 `VSENSE_P` 网络、非 Kelvin 采样 | 大电流/两路同时阶跃时误报 `VINOCP`，甚至进入 `FAULT_RECOVERY` 重启循环 | 当前板把 `VINOCP` 从"严重故障"降为**仅记录**（不进软件门禁）；新增 `chips[].stuck`（请求点亮但 ≥3 s 不在 NORMAL）与 `STUCK` 日志/网页提示；不自动降额/斜坡（按硬件问题处理） | `safety_sm.c`（`SUPPLY_CRIT`/`SUPPLY_LOGONLY`、`chip_stuck_track`、`cmd_ledclr`），`lightbar_out.c` |
| **OUT4 悬空**、`LED_SET` 设成 3 串 | 每次上电 `LED_STATUS` bit12 (`INVSTRING`) 置位；这是"预期行为"不是故障 | 故障统计只取低 3 串（`CONFIG_LB_STRINGS_PER_CHIP=3`），忽略 `INVSTRING`；网页 `hw.*.invstring` 显示 1 属正常 | `safety_sm.c: led_fault_track`, `web_ui.c: hw_strings` |
| MODE 电阻硬接（已返修为 **Hybrid** 调光） | 固件不能切调光模式，只能按当前模式写寄存器 | 亮度统一走 `DISPLAY_BRT`（BRT_MODE=2，200 ms sloper）；`LED_CURR_CONFIG` 只作每串电流上限；启动时读 `1Eh` 校验 MODE_SEL（期望 5/1） | `lightbar_out.c`、`app_main.c` 的指纹日志 |
| `ISET` 固定、每颗驱动 3 串 × 150 mA | 电流上限不可超过 150 mA/串；满载热与输入电流受硬件限制 | `LB_CODE_DEFAULT/MAX=3840`（约 150 mA）；`LED_CURR_CONFIG` 只配置一次；网页可降电流上限（80/100/130/150 mA） | `board_pins.h`、`lightbar_out.c`、`web_ui.c` |
| 只有 **1 颗 WS2812C**（3.3 V，GPIO15） | 不能显示文字/矩阵，只能表达颜色语言 | `CONFIG_LB_WS2812_COUNT=1`；固定颜色语义（见 `rgb_status.c`）+ 亮度/静默开关 | `rgb_status.c`, `ws2812.c` |
| SHT40 为 **AD1F（0x44）** 版本 | 地址固定 0x44，无 ADDR 引脚可切 | 组件名沿用历史 `sht41`，支持 SHT4x 全家桶；`LB_ADDR_SHT41 0x44` 是唯一地址；传感器失败不触发回滚，读不到板温期间灯光照常可点亮，但 `temp_valid=0` 且状态灯红色闪烁（过温保护降级） | `components/sht41/`, `tps_bus.c`, `board_pins.h` |
| **4 MB Flash**，OTA 槽 1.875 MB/个 | app 已占约 95%，加蓝牙实测 2.25 MB 装不下；分区表末尾还空着 128 KB（见第 11 节）；OTA 不改分区表 | 关闭蓝牙，配对只走 IP/on-network；`CONFIG_COMPILER_OPTIMIZATION_SIZE`；嵌入式网页未压缩（后续可 gzip 省约 57 KB）；NVS 64 KB 与 Matter 共用 | `partitions.csv`, `sdkconfig.defaults`, `app_matter.cpp` |
| 原生 **USB-Serial-JTAG** 是唯一烧录/串口口；UART0 未引出 | 没有独立 UART 排针；CLI 只能经 USB CDC | `idf.py -p COM4` / 串口监视走 USB-JTAG；CLI 提示符 `lb>` | `safety_sm.c: console_task` |
| 驱动由 VBUS 供电，**寄存器跨 MCU 复位保持** | 热复位后驱动还在上次配置；必须防止一上电就按旧值点亮 | `safety_sm_recorder_boot()` 先记录原始状态并**立即写 DISPLAY_BRT=0**；每秒检查 `USER_CONFIG1` 指纹，掉配置（POR/brownout）自动重配 | `safety_sm.c`、`lightbar_out.c` |
| PD 首次上电偶发无反应 | 可能与 CH224K 协商时序/3.3 V 启动重叠有关（未最终定论） | 固件不做特殊处理；上电失败时拔插 VBUS 重试 | — |

## 逐项说明

### 1. TPS92390 EN 硬接 VDD33：不能软件复位驱动

数据手册（SNVSBY7 §7.4.9）明确：`ALL_LED_FAULT`（FSM `0x13`）锁存状态**只能靠拉低 EN 退出**；
`§7.4.2` 还要求 EN 低至少约 400 ms 才能完成放电。当前把 EN 接到 VDD33，等价于：

- 软件无法关断芯片；`safety_sm` 的 `ARM_OK / DISARMED / NOCHIPS / BLOCKED_CRCERR / FAULT_LOCKOUT` 是**软件门禁**：
  关闸时把 `DISPLAY_BRT` 写 0，但芯片本身仍带电、寄存器仍在、boost 仍使能（空载时还会发热）；
- 所有 `ALL_LED_FAULT`、LED 串 open/short 的"锁存/禁用直到 power cycle"都不能靠软件清除；
- 无灯串或故障时 boost 可能一直顶着空载高压，电流/温度影响见历史实测；
- 软件无法对单颗驱动做 EN 复位（两颗也不能分别复位）。

固件对应实现（不要误改）：

- `safety_sm.h` 顶部注释、`lightbar_out.c` 的 `lightbar_out_apply()`、`safety_sm.c` 的
  `safety_sm_reprobe_strings()`（`#if CONFIG_LB_REV_NEW` 分支才是 EN 拉低 500 ms 的软件复位；
  `#else` 返回 `ESP_ERR_NOT_SUPPORTED`）；
- `h_reprobe`（`POST /api/strings/reprobe`）返回
  `{"ok":0,"reason":"EN hardwired on this board - power cycle VBUS"}`；页面上的「重新检测灯串」
  按钮在 PCB3_3 上同样只是提示断电；
- `led_fault_track()` 发现 `LED_STATUS` 某串故障 → 记录 `"disabled by chip until power cycle"`，
  并尝试清中断状态位（注意：只是清状态位，**不能让被禁用的串重新工作**）；
- `chip_stuck_track()`：当某路被要求点亮、芯片 ACK 但 FSM 连续 ≥3 s 不在 NORMAL → 记
  `STUCK ... needs VBUS power cycle (EN hardwired)`，网页/状态灯提示（典型是 VINOCP 重启循环）；
- 页面提示与恢复指引（`web/index.html` / `app.js`）按"拔掉灯具电源（USB-C）再插上"处理。

**交叉审查**：如果看到 `CONFIG_LB_REV_NEW` 分支里 GPIO10/11 控制 EN 的代码，不要在当前板
打开它——当前板那两个 GPIO 并没有接到 EN。也不要试图用 I²C 复位命令代替 EN（手册不支持）。

### 2. INT 未接：1 Hz 轮询替代中断

- 故障检测延迟最大约 1 s（`monitor_task` 的 1 Hz 周期），比硬件中断慢；
- 状态灯/网页读数来自轮询结果；`INT` 引脚没有配置 GPIO/ISR；
- 适用故障：过温（SHT40 采样+软件阈值）、驱动 SUPPLY/BOOST/LED_STATUS、FSM 状态、
  `USER_CONFIG1` 掉配置检测。

### 3. CH224K（PD 受电）：CFG 悬空、PG 未接

- 当前板 CFG 未拉固定档，实测默认协商到 20 V —— 属于"恰好可用"，**不是**可靠设计；
- PG 没有接 MCU；`board_pins.h` 的 `LB_PD_PG_GPIO`/`LB_VBUS_ADC_*` 是后续硬件预留，当前代码
  没有读取它们；固件无法判断 PD 是否协商成功，也不能在 5 V 下跌额/拒绝点灯；
- 若首次上电偶发无反应，可能与 PD 协商/3.3 V 启动时序有关，但当前板无监测手段，仅能通过
  拔插 VBUS 恢复。

### 4. UVLO 悬空：输入欠压保护缺失

- pin 18 应经分压从 VIN 采样，阈值 0.787 V（典型）；当前悬空 → `VINUVLO_STATUS` 不会置位；
- 固件仍把 `VINUVLO` 列在 `SUPPLY_CRIT` 中（代码本身没错，换到有分压的硬件即生效）；
- 当前板输入跌落不会触发驱动 UVLO，只能靠 VDD 内部欠压/`VINOCP`/过温等其它保护。

### 5. 输入电流采样共用 `VSENSE_P`：VINOCP 误报

- 当前板 `VSENSE_P` 共用 VBUS 节点、非 Kelvin 取样，且采样网络按 5 V 缩放；高电流时
  芯片看到的压差远大于采样电阻本身，结果在约 115–130 mA/串就可能误跳 `VINOCP`；
- 两颗同时大幅阶跃时，高开关频率那颗（冷光 U4）更容易进入
  `VINOCP → FAULT_RECOVERY → 重启 → 再跳` 循环，且只有拔 VBUS 才能退出；
- 固件在 PCB3_3 上把 `VINOCP` 从 `SUPPLY_CRIT` 中去掉，改为 `SUPPLY_LOGONLY`（只记录/不清门禁），
  因为这是硬件采样回路的问题，不是真实过流；
- `chip_stuck_track()` 负责把"某路被要求点亮但芯片一直不在 NORMAL"暴露出来（`chips[].stuck`、
  `driver: "stuck"`、网页红框、状态灯白闪），避免"页面显示 ok 但一路不亮"；
- 固件**不做**软件斜坡/自动降额（2026-11-08 决定：由硬件改版解决）；`CONFIG_LB_REV_NEW`
  分支里 `VINOCP` 重新作为 serious fault 处理；
- 板上既有返修：R15/R37 各并一颗 110 mΩ（降低采样电阻、提高门限）——属于硬件状态，固件不感知。

### 6. OUT4 悬空与 INVSTRING

- 当前板每颗驱动实际使用 OUT1–OUT3 三串（`CONFIG_LB_STRINGS_PER_CHIP=3`），OUT4 悬空；
- 手册要求未使用的 OUTx 接地，否则上电 `INVSTRING`（LED_STATUS bit12）会置位；当前板就是
  这样，因此每次上电 `LED_STATUS=0x1000` 属**预期**；
- 固件处理：`led_fault_track()` 只看 `(led & 0x0F) & ((1<<3)-1)`（前 3 串）；`INVSTRING` 不在
  故障判定里；`web_ui.c` 把 `1Eh` 的 `string_cfg` 映射成 `hw.*.strings`，并显示 `invstring`；
  网页/状态里出现 `OUT4 未用` 是正常的。

### 7. 调光模式（MODE）硬接为 Hybrid

- 当前板 MODE 电阻已改为 Hybrid 档（`1Eh` 的 `MODE_SEL` 期望 5/1）；固件不写 MODE 引脚，
  仅在启动日志里打印 `identity` 指纹（06/08/0A/0C/1E）用于确认配置；
- 亮度只通过 `DISPLAY_BRT`（模拟电流调光，BRT_MODE=2，200 ms sloper）；
- `LED_CURR_CONFIG` 是每串最大电流（`0xF00`=约 150 mA），每次芯片配置写一次，不随亮度变化；
- 若换成不同 MODE 档的板子，`1Eh` 指纹会不同，日志会显示 `MODE_SEL` 异常；先核对硬件返修。

### 8. 电流上限与档位

- `ISET=19.502 kΩ` → 满量程约 160 mA；`board_pins.h` 定义 `LB_CODE_DEFAULT=LB_CODE_MAX=3840`
  （约 150 mA/串）；
- `lightbar_out_set_current()` 将网页/CLI 设定夹到 `LB_LED_CURRENT_MAX`（150 mA）；`level_cap`
  限制总亮度（`/api/cap`，8..254，持久化）；
- 网页提供 150/130/100/80/50 mA 档位；旧文档中的 130 mA 默认值已过时，实际默认 150 mA。

### 9. 状态灯：单颗 WS2812C（3.3 V）

- 只有 GPIO15 上的一颗（`CONFIG_LB_WS2812_COUNT=1`），不是灯带/矩阵；
- 颜色语义固定，见 `rgb_status.c` 顶部列表与网页「说明」页：白常亮=正常运行（静默模式关闭时）、
  白闪=有串被禁用/驱动 stuck、蓝闪=配对窗口、红闪=严重故障/重试锁定或测不到板温、紫闪=过温、琥珀=CRCERR、
  洋红=两颗驱动都无 ACK、暗青=启动/未开闸；
- 静默模式（`quiet`）只熄灭"白色常亮"；其余事件照常显示；亮度 0 会全局熄灭（含故障）。

### 10. SHT40 / 0x44

- 板上 SHT40 的型号后缀决定 I²C 地址（AD1F = 0x44；AD2F = 0x45）；当前板是 0x44，固件把
  `LB_ADDR_SHT41` 硬编码为 0x44（`board_pins.h`），代码里没有自动探测；
- 组件名 `sht41` 是历史命名，实际实现兼容 SHT40/41/45（命令集相同，见 `components/sht41/sht41.h`）；
- SHT4x 校验失败/缺失时：启动日志报错，但**不会**让 OTA 回滚（避免因一个坏读数丢掉好固件）；
  连续 5 次读不到板温后将 `temp_valid` 置 0 并置位 `LB_ST_NO_TEMP`（状态灯红色闪烁，不受静默模式屏蔽），
  但两路输出保持允许（过温保护降级）；连续 3 次读到后恢复；上电没应答的传感器每秒重新探测一次；
- 过温阈值默认 80 °C 触发、68 °C 持续 3 s 恢复（CLI `ot` 可改，非持久化）。

### 11. 4 MB Flash、无蓝牙、分区约束

- `partitions.csv`：`nvs` 64 KB、`nvs_keys` 4 KB、`otadata` 8 KB、`phy_init` 4 KB、`fctry` 12 KB、
  `ota_0`/`ota_1` 各 `0x1E0000`（1.875 MB），到 `0x3E0000` 为止；Flash 末尾还有 `0x20000`（128 KB）
  没有分配（每个槽可以改成 `0x1F0000`，多 64 KB，但改分区表要用串口重烧）；
- 当前 app 二进制约 1.87 MB（约 95.2%）；再加功能前先看 `firmware/build/lightbar.bin` 大小；
- 曾尝试开启 `CONFIG_BT_ENABLED` + `CONFIG_ENABLE_CHIPOBLE`：镜像到约 2.25 MB，超过 OTA 槽，
  且当时 4 MB 分区无法调整 app 槽，所以最终**放弃蓝牙**；配对码的 rendezvous 声明为
  `kOnNetwork`（IP 配网），Matter mDNS 广播 `nn`/`dt` 由 `chip_project_config.h` 与 Kconfig 配置；
- `fctry` 是 `data, nvs` 的 12 KB 分区，当前固件**未使用**（`CONFIG_ENABLE_ESP32_FACTORY_DATA_PROVIDER`
  未开、`flash_args` 不烧 `fctry`）；可用作后续专用数据/日志，但不在本次实现内；
- 改分区表需要 USB 重新烧录（OTA 只更新 app 分区），不要指望 OTA 调整 NVS/日志容量；
- NVS 实测（`GET /api/diag` 的 `nvs` 字段）：总 2016 条（约 64 KB），已用约 452 条（约 14.5 KB），
  空闲约 1564 条（约 50 KB），9 个 namespace；`lb` namespace 存灯光目标/设置/启动飞行记录等。

### 12. USB-Serial-JTAG 与烧录

- C6 原生 USB（GPIO12/13 复用）既是下载口也是串口，当前板没有独立 UART0 排针；
- 串口 CLI 通过 USB-Serial-JTAG 的 CDC 端口（本机为 COM4）；日志/CLI 共用；
- 首次烧录用 `idf.py -p COM4 flash`（或 esptool），之后用网页 `/update`；
- BOOT 按钮 GPIO9 只用于进入下载模式；`board_pins.h` 有 `LB_BTN_GPIO` 定义，但当前固件没有实现
  arm/disarm 按钮手势（只有串口/网页/控制器命令）。

### 13. 驱动寄存器跨 MCU 复位保持

- TPS92390 由 VBUS 供电，MCU 复位（软件重启/看门狗/OTA）时驱动不会掉电，`DISPLAY_BRT` 等寄存器
  保持上一次值；若不做处理，热重启后会按旧配置继续亮；
- `safety_sm_recorder_boot()` 在任何写寄存器之前先读原始 SUP/BOOST/LED_STATUS/FSM/1Eh 并存入
  `hist`（NVS），然后立刻写 `DISPLAY_BRT=0`；`lightbar_out_configure_chip()` 之后重新配置；
- `safety_sm.c` 每秒读取 `USER_CONFIG1`（0x0A）与期望值（默认 `0x0AA3` 等）比较，若芯片意外
  掉电/复位（POR/ brownout），识别为 `POR` 事件、重新配置并 `evlog("sm", "chip %d lost config ...")`；
- 当前默认关闭启动寄存器自检（`CONFIG_LB_BOOT_SELFTEST=n`），`CLI m1` 可手动跑；自检同样遵守
  BRT=0 安全约定。

### 14. 上电/PD 冷启动问题（未定论）

- 用户现象：接 PD 后首次上电常"没反应"，拔插一次才好；
- 现有证据：设备启动记录多次 POWERON，无 PWR_GLITCH；板上有 CH224K 协商与 3.3 V 启动时序的
  嫌疑（CFG 悬空、buck EN 直接挂 VBUS）；
- 固件目前没有针对性的补偿逻辑（没有 PG/ADC 监测可依赖）；可做的是排查 5 V/20 V、VBUS 与
  3.3 V 上电波形；后续硬件建议见内部硬件改版需求清单（不在本仓库）。

## 报告问题前的判断清单

- [ ] 看到 `driver: "latched"` / `FSM 0x13` / `OUTx 开路` 后，是否已经**断 VBUS 再上电**？
      当前板 EN 硬接，软件无法清除。
- [ ] 看到 `INVSTRING=1`、`OUT4 未用` 是否知道这是当前板 3 串配置的预期结果？
- [ ] `VINOCP` 出现但灯仍亮/仅日志：当前板是**已知硬件采样问题**（log-only），不是固件漏保护。
- [ ] `chips[].stuck=1` 且 `STUCK ... needs VBUS power cycle`：先断电重启；不是"重新检测灯串"按钮能解决的。
- [ ] 高亮度/两路同时满载触发过温或 `VINOCP`：优先降亮度/电流上限，或等硬件改版。
- [ ] 添加蓝牙/大功能前：先看 `lightbar.bin` 与 1.875 MB 槽的大小差。
- [ ] 怀疑 App 与网页状态不同步：看 `/api/status` 的 `light` / `matter` / `matter.db_*` 三组读数
      （见 `docs/TESTING.md`）。
