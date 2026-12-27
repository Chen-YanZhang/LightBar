# 系统架构

> 本文描述 0.9.4 固件的整体结构。硬件限制导致的妥协见
> [HARDWARE_COMPAT.md](HARDWARE_COMPAT.md)，逐文件职责见 [CODE_MAP.md](CODE_MAP.md)。

## 1. 总览

```
                    ┌───────────────────────────── ESP32-C6 ─────────────────────────────┐
 USB-PD 20V ──► CH224K ──► VBUS ──► 3.3V buck (LGS5145) ──► VDD33                    │
                    │                     │                                            │
                    │                     ├─► TPS92390 U12 (0x3A, 暖 2700K, 3 串)     │
                    │                     ├─► TPS92390 U4  (0x3B, 冷 5000K, 3 串)     │
                    │                     ├─► SHT40 (0x44, 板温/湿度)                  │
 USB-C ──► ESP32-C6 USB-Serial-JTAG (COM 口 / 固件下载 / CLI)                         │
                    │                     ├─► WS2812 状态灯 (GPIO15, 1 颗)               │
                    └─ 2.4 GHz Wi-Fi ─────┴─► Matter over Wi-Fi / 网页 / OTA / mDNS      │
                                                                                        │
 控制面:  Matter(APP/HA) ─┐                                                             │
          网页 / HTTP API ─┼─► lightbar_out (目标 on/level/mireds) ─► 安全门禁 ─► I²C  ─► TPS92390
          CLI / 日光策略  ─┘                                       ▲                     │
                                                                   │                     │
 安全面:  safety_sm 1Hz 监视任务 ─► 状态机 / 过温 / 故障 ──────────┘                     │
 持久化:  NVS(lb namespace) + Matter NVS + OTA 元数据                                  │
```

- 两个 TPS92390 分别驱动暖/冷两路，每路 3 串 × 150 mA；混光由 `lightbar_mix` 计算。
- 所有输出都经过 `lightbar_out_apply()`；是否真正输出由 `safety_sm_gate_open()` 决定。
- 当前板硬件限制（EN 硬接、无 INT/PG、无 UVLO 等）见 HARDWARE_COMPAT。
- 没有蓝牙：Matter 配对走 IP/on-network（二维码/手动码 + mDNS）。

## 2. 启动顺序（`app_main.c`）

1. 打印 `LightBar <version> boot`、芯片信息、flash、reset reason；`evlog_init()` + 记录 boot。
2. `nvs_flash_init()`；若 NVS 满/版本不符则擦除重建。
3. `lb_ota_init()`：判断当前镜像是否处于 `PENDING_VERIFY`（OTA 待确认）。
4. `lb_time_init()`：时区/SNTP 初始化（Wi-Fi 起来后自动对时）。
5. `tps_bus_init()`：I²C 总线 + 两颗 TPS92390 慢速探测 + SHT40 存在性探测。
6. **`safety_sm_recorder_boot()`**：读原始 SUPP/BOOST/LED/FSM/1Eh 并写入 NVS 飞行记录；
   **立即把两颗芯片的 DISPLAY_BRT 写 0**（驱动寄存器跨 MCU 复位保持，防止热复位乱亮）。
7. 可选 `tps_selftest_run()`（`CONFIG_LB_BOOT_SELFTEST`，默认关闭；CLI `m1` 可跑）。
8. 纯数学自检：`lb_mix_selftest()`、`lb_solar_selftest()`；失败则 `boot_ok=false`。
9. `rgb_status_init()`（WS2812），SHT4x 自检（失败仅告警，不触发回滚）。
10. 至少一颗驱动 ACK，否则 `boot_ok=false`。
11. `safety_sm_start()`：启动 1 Hz 监视任务 + 串口 CLI 任务。
12. `solar_policy_start()`：日光跟随任务（默认 auto=off；Kconfig 可改初始值）。
13. `lightbar_matter_start()`：创建 Matter node/endpoint，启动 CHIP；创建过程中会播种属性影子。
14. `safety_sm_restore_light_target()`：从 NVS(`lb`) 恢复灯光目标，并调用
    `lb_matter_sync_target()` 把真实目标同步进 Matter 数据模型（必须在 Matter 创建之后）。
15. `web_ui_start()`：HTTP 服务器（端口 80）。
16. `wifi_prov_init()`：有凭据→纯 STA + 45 s 监督者；无凭据→开配网 AP。
17. 记录堆余量。
18. 若 `lb_ota_pending_verify()`：延时 3 s 后 `lb_ota_mark_valid(boot_ok)` → 成功确认或立即回滚。
19. 主任务进入 10 s 空闲循环。

## 3. 任务与并发

| 任务 | 入口 | 周期/触发 | 备注 |
|---|---|---|---|
| monitor | `safety_sm.c: monitor_task` | 1 Hz | 喂 task watchdog；轮询 I²C、温度、状态机、安全门禁、LED、持久化延迟保存 |
| console | `safety_sm.c: console_task` | 事件 | USB-Serial-JTAG 上的 `lb>` CLI |
| solar | `solar_policy.c: solar_task` | 60 s | 仅 auto=on 且时间有效时计算色温 |
| Matter/CHIP | `app_matter.cpp` + CHIP | 事件 | 属性写回调、会话、mDNS；WiFi/factory job 通过 `PlatformMgr().ScheduleWork` 回到此任务 |
| HTTP | `web_ui.c` | 请求 | `httpd`，栈 6144，`max_open_sockets=6`，`max_uri_handlers=24`，`lru_purge_enable=true` |
| mDNS | IDF mdns | 事件 | 优先级 5（`CONFIG_MDNS_TASK_PRIORITY`），与 Matter 共用一个栈 |
| prov supervisor | `wifi_prov.c` | 启动后最多 45 s | 有 Wi-Fi 凭据但拿不到 IP 时拉起配网 AP |
| prov scan/join | `wifi_prov.c` | 触发 | 扫描结果/加入结果回写 `s_state` |
| ap_stop | `wifi_prov.c` | 延迟 15 s | 拿到 IP 后给网页展示结果的时间再关 AP |
| OTA worker | `safety_sm.c: ota_worker` | CLI `ota <url>` 触发 | 从 URL 流式升级（网页 `/update` 直接在 HTTP 任务里流式写） |

锁/同步点：

- **`tps_bus_lock()`**：所有 I²C 访问（监视、配置、自检、CLI、网页诊断）必须持锁（递归互斥量）；`tps_bus` 的
  总线恢复（9 个时钟脉冲）只在初始化时做一次，运行中传输失败不会触发。
- **`evlog` 互斥量**：事件环形缓冲写入/读取（`evlog()` 可从任意任务调用）。
- **`rgb_status` 互斥量**：WS2812 刷新与亮度修改串行化。
- **`s_syncing`**（`app_matter.cpp`）：内部同步发布属性时置位，防止属性回调把"自己发布的"当成控制器命令
  （尤其不能误清日光跟随/诊断模式）。
- **CHIP 栈锁**：`attribute::update()` 内部已加 `esp_matter::lock::ScopedChipStackLock`；配对窗口
  API 在 HTTP 任务里直接多步调用 CHIP，因此在外层显式持锁。WiFi 连接/工厂复位通过
  `ScheduleWork` 投递到 Matter 任务执行。
- 注意：`s_target` 由 `lightbar_out.c` 内的临界区 `s_target_mux` 保护，提供字段级原子更新
  `lightbar_out_set_fields(on, level, mireds)`（传 `<0` 保持原值），避免多任务并发读-改-写互相覆盖；
  不要在 ISR 里调用 `lightbar_out_apply()`。
- `s_syncing` 是单个 bool，不是锁；所有内部发布都在调用者任务里同步完成（`attribute::update` 回调同步执行）。
  `lb_matter_sync_target()` 和 `lb_matter_report_diag()` 先拿 CHIP 栈锁再置位、放锁前清掉，所以 Matter
  任务看不到别的任务置的标志，多个任务可以同时调用（调用者：网页 light、日光任务、启动恢复、CLI、
  Matter 任务的 `kServerReady`、诊断上报）。

## 4. 控制链路

### 4.1 Matter → 设备

端点 1 = `ColorTemperatureLight`（设备类型 `0x010C`）：OnOff(0x0006) + LevelControl(0x0008) +
ColorControl(0x0300，CT 特性) + ModeSelect(0x0050) + 通用 cluster（Descriptor/Identify/Groups/Scenes）。
根端点有 OTA Requestor(0x0019)。

`attribute_cb()`（`app_matter.cpp`）：

1. `PRE_UPDATE`：
   - 诊断模式开启时，拒绝所有 OnOff/CurrentLevel/ColorTemperature 的控制器写入（`ESP_ERR_INVALID_STATE`，
     诊断模式拥有最高优先级，事件日志 10 s 限频）；`ModeSelect`（`Operating mode`）保持可写，供 HAOS
     查看 `Diagnostic` 或显式切回 `Normal`。
   - 其它写入放行。
2. `POST_UPDATE`：
   - ModeSelect `CurrentMode`：`Diagnostic` ↔ 诊断模式开关（`lightbar_out_set_diag`）。
   - OnOff/Level/CT：更新调试影子 `s_on/s_level/s_mireds`（供 `/api/status.matter` 观察）；若 `s_syncing` 直接返回（内部发布）。
   - 否则记录被写入的单个字段，调用 `lightbar_out_set_fields()`（影子值**不再**回写覆盖 `s_target`），
     并记录 `evlog("matter", ...)`。
   - 手动写色温会 `solar_policy_note_manual_ct()`，退出日光跟随。

### 4.2 网页 → 设备

`POST /api/light`（`web_ui.c: h_light`）：解析 `on/level/mireds`（省略字段=保持原值）→
诊断模式守卫（诊断中忽略普通命令；`on=0` 为退出出口）→ `lightbar_out_set()` →
若在诊断模式则 `lightbar_out_set_diag(NULL)` → `lb_matter_sync_target()` → 返回 `applied`（门禁是否打开）等。
其它写接口：`/api/cap`、`/api/cur`、`/api/tune`、`/api/led`、`/api/diagdrive`、`/api/prov`、
`/api/pairing`、`/api/factory_reset`，详见 [HTTP_API.md](HTTP_API.md)。

### 4.3 日光跟随

`solar_policy.c` 仅改色温（`mireds`），每 60 s 计算一次（太阳高度 → mireds），调用
`lightbar_out_set_mireds(m)`（只写色温，不回写开关和亮度）后 `lb_matter_sync_target()`。手动写色温（Matter/网页/CLI）
会 `solar_policy_note_manual_ct()` 关闭 auto。网页 `POST /api/auto` 可开关；状态见
`/api/status.auto`。

### 4.4 输出级（`lightbar_out.c`）

- `s_target` = {on, level 0..254, mireds}；`lightbar_out_set()` 更新目标并 `lightbar_out_apply()`。
- `lightbar_out_apply()`：
  - `s_inhibit` 或安全门禁未开 → 返回 `ESP_ERR_INVALID_STATE`（不写 BRT）；拿到总线锁之后再查一次
    （等锁期间门禁可能已经关闭）；
  - 正常模式：`lb_mix(level, mireds)` → warm/cold 0..65535；`level_cap` 限制总亮度；
  - 诊断模式：warm/cold 由 `warm_pct/cold_pct` 直接换算 0..65535（绕过混光），并忽略亮度目标；
  - 每颗芯片：首次配置（USER_CONFIG1、LED_CURR_CONFIG，必要时写 0 再配置）→ 写 `DISPLAY_BRT`；
  - `brt_min`：保证 lvl>0 时至少 1 个 DAC LSB，不写成全黑；
  - 更新 `s_brt_goal[]` 供 stuck 检测。
- `lightbar_out_set_current()`：设置每串电流上限（`LB_CODE_MAX` 夹紧）；持久化。
- `lightbar_out_set_tuning()`：改 USER_CONFIG1 的 slope/dither/扩频参数；持久化。
- `lightbar_out_set_diag()`：切换诊断模式并 `lb_matter_report_diag()`。
- `lightbar_out_emergency_off()`：门禁关闭/OTA 前强制 BRT=0（每颗芯片最多写 3 次）。
- `lightbar_out_hold_off()`：监视任务每秒调用一次；门禁关闭或输出被 inhibit（OTA、恢复出厂）期间重写
  BRT=0，其余时候什么都不做。

### 4.5 安全门禁（`safety_sm.c`）

状态机：`BOOT → NOCHIPS / DISARMED / BLOCKED_CRCERR / FAULT_LOCKOUT / ARM_OK`。
`ARM_OK` 表示软件门禁打开（允许往 BRT 写值）；当前板 EN 硬接，并不代表硬件被"武装"。
严重故障关灯后最多自动重开 5 次（`CRIT_RETRY_MAX`）；用完后停在 `FAULT_LOCKOUT`，保持关灯，直到重启
或 CLI `clr`。点亮且无严重故障的时间累计满 600 s 后计数清零（关灯期间不计，严重故障再次关闭门禁时重新计）。

1 Hz 监视内容：

- 两颗芯片的 `SUPPLY_FAULT`/`BOOST_FAULT`/`LED_STATUS`/`FSM`/`1Eh`；
- 板温（SHT40）与过温滞回（默认 80 °C 触发、68 °C 持续 3 次采样恢复；`ot` CLI 可临时改阈值）；
- LED 串故障（只看已配置的 3 串；`INVSTRING` 忽略）；ALL_LED_FAULT 锁存提示；
- `chip_stuck_track()`：请求点亮但 FSM 连续 ≥3 s 非 NORMAL → `STUCK`（VINOCP 循环）；
- `USER_CONFIG1` 指纹变化 → 判定芯片掉电/复位 → 重新配置；
- 上一次 `lightbar_out_apply()` 有写失败，或有芯片当时没应答被跳过而现在恢复应答 → 下一轮开头补一次
  `apply()`（写失败最多连续重试 5 次；门禁关闭或输出被 inhibit 时不补）；
- 严重故障掩码 `SUPPLY_CRIT`（当前板 `VINOCP` 为 log-only，其余按手册）+ `BOOST_CRIT`；
- 状态变化时写 `evlog("sm", ...)`；门禁关闭时 `lightbar_out_emergency_off()`，重新打开时 `lightbar_out_apply()`；
- 保存灯光目标：目标变化后延迟约 5 s 批量写 NVS（`persist_light_target_poll`），避免滑条每步写 Flash。

过温保护：`thermal_poll()` 生效。读不到板温时（SHT4x 没应答，或连续 5 次读失败）将
`/api/status.temp_valid` 置 0 并置位 `LB_ST_NO_TEMP`（状态灯红色闪烁，不受静默模式屏蔽），
但软件门禁保持打开、LED 照常可点亮（过温保护降级）；连续 3 次读到后恢复；上电没应答的传感器每秒重新探测。

### 4.6 状态灯（`rgb_status.c`）

颜色语言固定（网页「说明」页同步文档）：

| 颜色 | 含义 |
|---|---|
| 白常亮 | 正常运行（ARM_OK、门禁开、无串故障） |
| 白闪 | 运行中但 ≥1 串被驱动禁用，或驱动卡在故障恢复循环 |
| 蓝闪 | Matter 配对窗口打开（最高优先级） |
| 暗青常亮 | 启动/未开闸但芯片在线 |
| 琥珀常亮 | 上电 CRCERR 锁存 |
| 红闪 | 当前严重故障、自动重试次数用完（`FAULT_LOCKOUT`），或板温传感器未响应/连续读失败（`LB_ST_NO_TEMP`，灯光照常但过温降级） |
| 紫闪 | 板温超阈值 |
| 洋红常亮 | 两颗 TPS92390 都无 I²C 应答 |

静默模式（网页「状态灯常亮」开关，`/api/led quiet=`，NVS `ledq`）只熄灭"白色常亮"；
其它状态仍是事件，照常显示。亮度 `ledb` 为全局 0..255（0=全灭，含故障）。`rgb_status_poll()` 在
monitor 1 Hz 周期里调用。

## 5. Matter 细节

### 5.1 身份与广播

- `chip_project_config.h`：VendorName `Yanzhanc`、ProductName `LightBar with SunLike LED`、
  HardwareVersionString `Engineering Sample`；VID/PID 用测试值 `0xFFF1/0x8000`，DAC 为测试证书。
- 配对码：出厂固定 PIN `20202021`、discriminator `3840`（0xF00）——Espressif 测试默认值，**所有设备相同**；
  这是 DIY 内网设备的已知取舍。
- Setup Payload：`kStandard` flow、rendezvous = `kOnNetwork`（不声明 BLE）；QR/手动码由
  `lb_matter_setup_code()` 用 CHIP 的生成器生成。
- mDNS（打开配对窗口/未配网时）：`CHIP_DEVICE_CONFIG_ENABLE_COMMISSIONABLE_DEVICE_NAME=1` +
  `DEVICE_NAME="LightBar with SunLike LED"`（TXT `nn`）；`CONFIG_ENABLE_COMMISSIONABLE_DEVICE_TYPE=y` +
  `CONFIG_DEVICE_TYPE=268`（0x010C，TXT `dt`）。这些在 `chip_project_config.h` 与 `sdkconfig.defaults` 中。
- 运行期：CHIP 用 IDF mDNS 发布 `_matter._tcp`（主主机名由 CHIP 设为 Matter operational name，
  例如 `DC1ED5880608.local`）；网页名 `lightbar-XXXX.local` 通过 delegated hostname 共存。

### 5.2 属性影子与同步（重要）

`app_matter.cpp` 维护 `s_on / s_level / s_mireds`（"影子"）。历史坑：

- `CurrentLevel` 是 **nullable uint8**，`ColorTemperatureMireds` 是 **非 nullable uint16**
  （esp_matter 生成的代码分别用 `nullable<uint8_t>` 与 `uint16_t` 创建）；类型不匹配时
  `attribute::update()` 会报错，早期代码忽略返回值 → 网页改了、HA 不动。
- `set_val()` 若发现值未变化返回 `ESP_ERR_NOT_FINISHED`，`update_or_report()` 把它转成
  `ESP_OK` **并跳过 POST_UPDATE 回调**。所以开机时 Matter 从自身 NVS 恢复的 `NONVOLATILE`
  属性（如 CurrentLevel=1）不会自动更新影子（影子可能还是编译默认 200）；之后控制器写色温时，
  回调按旧影子把灯"点亮"到 200 —— 这是"灯自己亮了"的根因。
- 修复后 `lb_matter_sync_target()`：
  1. 诊断模式开启 → 转 `lb_matter_report_diag()` 并返回；
  2. 否则**无条件**发布 OnOff / CurrentLevel / CT（值相同=库内 no-op）；
  3. 所有发布成功才把影子对齐到当前目标；失败保留影子并打 `ESP_LOGW`。
- 启动时 `lightbar_matter_start()` 先用当前输出目标播种影子；`safety_sm_restore_light_target()`
  再把 NVS 目标推给 Matter；`kServerReady` 事件里也再同步一次。
- `lb_matter_report_diag()`：诊断模式下把物理输出换算成 on/level/CT 并发布（`s_syncing`），
  同时更新 ModeSelect `CurrentMode`；退出诊断时 `lb_matter_sync_target()` 恢复真实目标。
- `GET /api/status.matter` 暴露 `{on, level, mireds}`（影子）与 `{db_on, db_level, db_mireds}`
  （直接从数据模型读），便于验证同步；两者与 `light` 应一致。
- 当前已知取舍：诊断模式期间，控制器写 OnOff/Level/CT 被 `PRE_UPDATE` 拒绝（返回错误），
  只有 OnOff=false 作为安全出口；这是为了让"诊断模式不被自适应灯光的色温/亮度回写踢掉"。

### 5.3 多生态（multi-admin）与配对窗口

- 设备已加入多个 fabric（HA / Apple Home 等）时，fabric table 保存全部管理员；具体数量见启动日志
  `matter: server ready (fabrics=N)`；`/api/status.commissioned` 只表示是否已加入（>0），不是数量。
- `GET /api/pairing`：返回 `open/ours/remaining/manual/qr/commissioned`。`ours=1` 表示窗口是**本设备**
  打开的（此时 `manual/qr` 是临时随机码）；`ours=0 & open=1` 表示窗口由其他生态（如 HA）打开，
  本设备不知道对方临时码。
- `POST /api/pairing action=open[&secs=180..900]`（默认 600 s）：
  随机 27-bit passcode（1..99999998）、随机 12-bit discriminator、16 字节随机 salt（硬件 TRNG）→
  PBKDF2-HMAC-SHA256 2000 次 → SPAKE2+ verifier → `OpenEnhancedCommissioningWindow(...)`。
  设备是**自己生成**临时码的，不依赖 HA 下发；如果已有窗口打开则返回 `{"ok":0,"err":"busy"}`。
- `action=close` 关闭窗口。
- 规范限制：同一时刻只能有一个配对窗口；HA/Apple 侧打开时，本页按钮应提示使用对方界面显示的码。
- 注意：设备没有 BLE，iOS/Android 配网器必须能走 IP/on-network 发现；Apple Home 是否接受该路径需实测。

### 5.4 WiFi 凭据与工厂复位（避免 CHIP 栈锁 panic）

网页 `POST /api/prov` → `wifi_prov_connect()` → `lb_matter_wifi_connect()`（`app_matter.cpp`）把
`ConnectWiFiNetwork` 投递到 Matter 任务（`PlatformMgr().ScheduleWork`）。不能在 HTTP 任务里直接调
CHIP 的 WiFi/factory API（会触发栈锁断言重启）。工厂复位/忘记网络同理走 `schedule_wifi_job`。
`lb_matter_wifi_station_pause()` 用于 join 失败后停掉 ConnectivityManager 的 100 ms 重试。

## 6. Wi-Fi 配网、命名与 mDNS

### 6.1 配网流程

- 有凭据：`wifi_prov_init()` 设 DHCP 主机名 → 立即 `wifi_prov_stop_ap()` 强制纯 STA（防幽灵 AP）→
  启动 45 s `supervisor_task`；45 s 内拿不到 IP 则拉起配网 AP。
- 无凭据：`wifi_prov_start_ap()` 开开放热点 `LightBar-ES-<softAP MAC 后两字节>`（例如 `LightBar-ES-0609`），
  通道 1、最多 2 连接、`WIFI_AUTH_OPEN`；同时设置 `WIFI_MODE_APSTA` 以便扫描；
- `GET /api/scan[?start=1]`：异步扫描（`scan_task`，最多 7 s），结果 `nets[]` 含 ssid/rssi/secure；
- `POST /api/prov ssid=&pass=`：`join_task` 轮询 20 s；成功→保持 AP 15 s 给页面展示后再关；
  失败→`LB_PROV_FAILED` 并暂停 Matter STA 重试；页面可重试/重新扫描；
- `GET /api/prov`：state（idle/ap/connecting/connected/failed）、ap_active、ap_ssid、ip、
  hostname/url/host、manual_code/qr、commissioned。

### 6.2 设备名与地址

- SSID：`LightBar-ES-<softAP MAC[4..5] 大写>`（`esp_read_mac(ESP_MAC_WIFI_SOFTAP)`；softAP MAC = base+1）；
- 主机名：`lightbar-<softAP MAC[4..5] 小写>`，例如 `lightbar-0609`（与 SSID 同四位，零配置）；
- DHCP option 12：`esp_netif_set_hostname()` 在 DHCP 启动前设置为同一名字；
- mDNS：CHIP 作为主主机名拥有者；网页名通过 `mdns_delegate_hostname_add()` 发布 A 记录 +
  `_http._tcp`（TXT `model=LightBar`, `version=<app version>`）。若 CHIP 还没设主主机名，
  服务注册会失败 → 500 ms 定时重试（`mdns_try_once`）；拿到 IP 时调用 `mdns_announce(ip)`；
  IP 变化时先 `mdns_delegate_hostname_remove` + `mdns_service_remove_for_host` 再重发布（goodbye）。
- 访问方式：`http://lightbar-XXXX.local/`（mDNS，Windows/Apple 好；Windows 首次解析约 1–3 s）、
  `http://lightbar-XXXX/`（若路由器本地 DNS 注册了 DHCP 名；Android 可走）、或直接 IP。
  mDNS 记录 TTL=120 s，改 IP 时清缓存见上。

### 6.3 幽灵热点（`ESP_XXXXXX`）的根因与不变量

旧固件关闭 AP 时只清空 SSID 配置→驱动以空配置继续按出厂默认名信标；WiFi 驱动把 `opmode=APSTA`
与空 AP 配置存在自己的 NVS 里，热重启后自动恢复，形成"幽灵 AP"。当前不变量：

1. `stop_ap()` 不设条件：只要 mode≠STA 就 `set_mode(WIFI_MODE_STA)`；
2. `WIFI_EVENT_AP_START` 时若 `!s_ap_active` → 立即 `stop_ap()` 并 evlog `foreign AP start - forcing STA`；
3. 有凭据启动时在 `wifi_prov_init()` 里提前 `stop_ap()`（事件无关，覆盖 AP_START 早于 handler 注册的盲区）；
4. 我们在 `start_ap()` 里先置 `s_ap_active=true` 再切 APSTA；配置失败回滚 flag 并强回 STA；
5. GOT_IP 后：自己的 AP 给 15 s 宽限（网页要显示结果）再关；外来 AP 立即关；
6. AP 只有 `s_ap_active` 时才是"我们的"；`get_ap`/`fp` 相关诊断字段不要弱化。

## 7. OTA 与回滚

- `lb_ota.h` 定义两种入口：网页 `POST /update`（原始 `.bin` 字节流）与 CLI `ota <url>`
  （`esp_http_client` 流式下载，后台任务）。Matter OTA Requestor (0x0019) 也已启用（`CONFIG_ENABLE_OTA_REQUESTOR=y`）。
- 前置检查（`ota_precheck`）：非 busy、非过温；强制 `lightbar_out_inhibit(true)` +
  `lightbar_out_emergency_off()`（整个写 Flash 期间灯灭）；`esp_ota_begin` 写入下一更新分区。
- 结尾：`lb_ota_stream_end_and_reboot()` 设置启动分区并重启；失败/超时（10 次 recv timeout）→ abort 释放锁。
- 启动确认：`app_main` 最后若 `lb_ota_pending_verify()`，等 3 s 后 `lb_ota_mark_valid(boot_ok)`：
  `boot_ok` 由 `lb_mix`/`lb_solar` 自检 + 至少一颗驱动 ACK + Matter 启动成功 + HTTP 服务器启动成功
  决定（SHT4x 失败不算）；失败则
  `esp_ota_mark_app_invalid_rollback_and_reboot()` 立即回滚（不留 PENDING 隐患）。
- 版本号来自 `firmware/version.txt` → app descriptor → `lb_ota_version()` / `/api/status.version`。

## 8. 网页与前端

- `firmware/main/web/{index.html,style.css,app.js}` 通过 `EMBED_TXTFILES` 嵌入固件；
  `web_ui.c: send_asset()` 处理发送与长度；响应 `Cache-Control: no-store`。
- 5 个页签：概览、更新、配网、说明、高级（调试）；每 2 s `GET /api/status`；高级页加载 `/api/diag`、
  `/api/log`、`/api/qr?fmt=json` 等。
- 主题：`html[data-theme=light|dark]`，内联脚本在 CSS 前根据 `localStorage('lb-theme')` 或系统设置决定；
  右上角 ☀/🌙 切换，双击恢复跟随系统。
- 开关控件统一 `.switch`：开=绿色（浅 `#34c759` / 深 `#30d158`），关=灰；深色模式灰色规则限定
  `input:not(:checked)`，避免覆盖选中态。
- 无构建步骤/无外部依赖；离线可用；API 无鉴权（可信 LAN）。
- 前端只做展示与调用 API，不维护第二套状态；本地 `ledTouched/quietTouched/ddTouched` 只防轮询覆盖正在拖动的控件。

## 9. 持久化与日志

| 存储 | 内容 | 说明 |
|---|---|---|
| NVS（默认 64 KB，与 Matter 共用） | `lb` namespace：`bcnt` 启动计数、`hist` 24×24B 飞行记录、`tune`、`ledb`、`ledq`、`cur`、`lcap`、`lt_on/lt_lv/lt_mi` 灯光目标 | `safety_sm.c: nvs_save/nvs_load`；`safety_sm_save_settings()` 在配置改动时立即写；灯光目标变化后约 5 s 延迟写 |
| Matter NVS | fabric/ACL/group/会话/commissioning + NONVOLATILE 属性（OnOff/CurrentLevel/CT 等） | 由 CHIP/esp_matter 管理；勿手工擦除 |
| OTA 元数据 | `otadata` 分区 | bootloader/`esp_ota_*` 管理 |
| RAM `evlog` | 64 条 × 68 B（`t_ms/tag[8]/msg[56]`）事件环 | 重启清空；`GET /api/log`；`evlog_dump()` 供/网页 |
| RAM 目标/影子/诊断/配对状态 | 运行时 | 重启后：目标从 NVS 恢复；诊断模式退出；配对窗口关闭（除非重新打开） |

NVS 统计可在 `GET /api/diag.nvs` 查看（`used/free/total/ns`）。**持久化关键日志（NVS 环形）尚未实现**，
当前只有启动飞行记录 `hist` 是 NVS 持久化的；设计中（见 README/后续版本）不建议用文本日志直接塞 NVS。

## 10. 资源与约束（0.9.4 实测）

- Flash：app 约 1.87 MB / 1.875 MB 槽（约 95%）；4 MB 总 Flash 已满，分区表固定；OTA 不改分区表。
- RAM：DIRAM 静态约 208 KB/452 KB（46%）；运行 10 分钟后堆空闲约 180 KB，开机最低约 150 KB；
  `CONFIG_LWIP_MAX_SOCKETS=16`、`httpd max_open_sockets=6`、`CONFIG_MDNS_TASK_PRIORITY=5`。
- 无蓝牙（`CONFIG_BT_ENABLED` 未开）；Matter 配对仅 IP/on-network。
- 编译选项：`CONFIG_COMPILER_OPTIMIZATION_SIZE=y`、`CONFIG_ENABLE_OTA_REQUESTOR=y`、
  `CONFIG_USE_MINIMAL_MDNS=n`、`CONFIG_ENABLE_COMMISSIONABLE_DEVICE_TYPE=y`、`CONFIG_DEVICE_TYPE=268`。

## 11. 交叉检查的已知陷阱

1. **不要**在 Matter 回调里直接调用 `lb_matter_sync_target()`：会与 `s_syncing`/CHIP 回调相互嵌套；
   当前写法是 Web/日光/启动/CLI 才调用同步，Matter 写由回调直接落到 `lightbar_out_set`。
2. `lightbar_out_set()` 不会自动 `lb_matter_sync_target()`；新增写入路径必须显式同步（或只改内部状态）。
3. 诊断模式开启时：`lightbar_out_apply()` 用 `warm_pct/cold_pct`，忽略 `s_target.level` 与
   `level_cap`（诊断输出只受安全门禁、过温、严重故障约束）；不要把它当成普通亮度去夹紧；
4. `safety_sm_gate_open()` 为假时 `lightbar_out_apply()` 不写 BRT，但诊断模式/网页的 `applied` 返回值要以门禁为准；
5. 网页 `form_get()` 是手动解析 urlencoded，**每个参数都必须能独立取到**（曾在第一次 split 后截断缓冲导致
   只读到第一个参数）；不要改回原地破坏性解析；
6. 新增 HTTP handler 要检查 `reg()` 返回值并确认 `max_uri_handlers` 足够（当前 24，已用 22 个路由）；
7. 不要在 `monitor_task` 里做长时间阻塞（看门狗 5 s，超时会重启芯片）；I²C 访问持锁但单次读 100 kHz 很慢，已按需读取；
8. 不要在中断/高优先级任务里调用 `evlog`/NVS/网络。
