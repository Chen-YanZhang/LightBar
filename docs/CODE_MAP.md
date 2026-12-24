# 代码地图（逐文件职责）

> 路径均相对仓库根。每个源文件顶部也有一段 `@file` 头注释，说明职责、关键不变量和硬件限制。
> 先读 [HARDWARE_COMPAT.md](HARDWARE_COMPAT.md) 与 [ARCHITECTURE.md](ARCHITECTURE.md)。

## 启动与板级

| 文件 | 职责 | 关键点 / 修改提示 |
|---|---|---|
| `firmware/main/app_main.c` | 启动编排：NVS → 安全初态 → 自检 → 任务 → Matter/网页/配网 → OTA 确认/回滚 | 顺序敏感：`safety_sm_recorder_boot()` 必须最先碰驱动；`safety_sm_restore_light_target()` 必须在 `lightbar_matter_start()` 之后；启动确认在最后 |
| `firmware/main/board_pins.h` | 引脚/地址/电流常量唯一来源 | 当前板 PCB3_3 只用 I2C、WS2812、BOOT、SHT4x；EN/INT/PG/ADC 宏为后续硬件预留，`CONFIG_LB_REV_NEW=n` 时不生效；`LB_CODE_DEFAULT/MAX=3840` |
| `firmware/main/chip_project_config.h` | Matter Basic Information 字符串 + `nn`/`dt` 广播身份 | 修改 `DEVICE_NAME`/`DEVICE_TYPE` 会影响配网器显示；`dt` 必须与端点设备类型 `0x010C` 一致 |
| `firmware/main/Kconfig.projbuild` | `menu "LightBar"`：灯串数、WS2812、日光参数、`CONFIG_LB_REV_NEW` 等 | 改默认值后同步 `sdkconfig.defaults`（`sdkconfig` 由构建生成，不要手改提交） |
| `firmware/main/CMakeLists.txt` | main 组件源文件/依赖/嵌入网页 | 新增 .c/.cpp 要加到 `SRCS`；嵌入文件改动会重编 |
| `firmware/main/idf_component.yml` | 依赖 `espressif/esp_matter ~1.6` | 升级 esp-matter 前先评估 Flash/RAM 和 API 兼容 |
| `firmware/partitions.csv` | 4 MB 分区表 | nvs 64K / fctry 12K / ota_0/1 各 1.875 MB；改分区需 USB 重烧，OTA 不更新 |
| `firmware/sdkconfig.defaults` | 关键 Kconfig 默认值（sdkconfig 不入库） | mDNS 后端、socket 数、配对身份、任务优先级；不要提交生成的 `sdkconfig` |
| `firmware/version.txt` | 版本号 → app descriptor → `/api/status.version` | 每次行为变更递增；注释/文档-only 可不升 |

## 输出与安全（核心链路）

| 文件 | 职责 | 关键点 / 修改提示 |
|---|---|---|
| `firmware/main/lightbar_out.c/.h` | 目标状态 `s_target`、调光/混光/诊断驱动/电流上限/调音、TPS92390 配置与 `apply()` | 所有输出必须经 `apply()`；门禁/`s_inhibit` 时不写 BRT；`s_diag.on` 时绕过混光、忽略普通亮度目标；诊断模式不受 `level_cap` 限制（仅门禁/过温/故障约束）；`s_configured[]`/`s_brt_goal[]` 用于配置与 stuck 检测；不要绕过这里直接写驱动 |
| `firmware/main/safety_sm.c/.h` | 飞行记录（NVS `hist`）、1 Hz 监视状态机、故障/过温/串故障/stuck/POR、灯光目标持久化、串口 CLI、重探测 | 安全门禁在 `safety_sm_gate_open()`；当前板 EN 硬接导致 `ARM_OK` 仅是软件门；`reprobe` 在 `#else` 返回 `ESP_ERR_NOT_SUPPORTED`；`VINOCP` 在当前板是 `SUPPLY_LOGONLY`；`sscanf`/CLI 参数改动注意大小；不要在监视任务做长阻塞 |
| `firmware/main/tps_bus.c/.h` | I²C 总线管理、两颗 TPS92390 上下文、SHT4x 句柄、互斥锁、总线恢复 | 所有 I²C 访问必须 `tps_bus_lock()`；`tps_bus_init()` 做慢速探测；不要绕过锁直接读 |
| `firmware/components/tps92390/tps92390.c/.h` | TPS92390 寄存器级驱动（读写协议、字段、故障清位、wait_ready） | 数据手册 SNVSBY7 依据在 `.h` 顶部；低字节先行的字节序为实测确认；只访问偶地址寄存器；改协议前用 CLI `diag/regs` 实测 |
| `firmware/main/tps_selftest.c` | `m1` 寄存器自检（可选上电自检） | 遵守 BRT=0 安全约定；不写超过 `LB_CODE_MAX`；结束交还 `lightbar_out` 重新配置 |
| `firmware/components/lightbar_mix/lightbar_mix.c/.h` | 纯数学混光：level + mireds → warm/cold 0..65535，含 gamma 与自检 | 无硬件依赖；改曲线需跑 `lb_mix_selftest()`；色温范围来自 `LB_CT_COLD_MIREDS`/`LB_CT_WARM_MIREDS` |
| `firmware/components/sht41/sht41.c/.h` | SHT4x 温湿度驱动（SHT40/41/45 通用） | 地址由板上型号决定（0x44）；CRC/命令集按 D1 v7.3；不要按 SHT3x 命令写 |
| `firmware/main/rgb_status.c/.h` | WS2812 状态灯颜色语言、亮度、静默模式、Matter 配对标志 | 颜色语义固定（网页说明页同步）；`rgb_status_poll()` 由 monitor 1 Hz 调；静默只压制"白常亮"；WS2812 关闭时 stub |
| `firmware/components/ws2812/ws2812.c/.h` | RMT WS2812C 驱动(GRB 重排) | 单颗配置；改时序需核对 WS2812C 规格；亮度由 `rgb_status` 设置 |

## Matter 与配网/网络

| 文件 | 职责 | 关键点 / 修改提示 |
|---|---|---|
| `firmware/main/app_matter.cpp/.h` | Matter 节点/端点、属性回调与影子同步、诊断模式优先级、配对窗口随机码、二维码载荷生成、WiFi/工厂 job 投递、OTA Requestor | **最易踩坑**：nullable/非 nullable 属性类型；`attribute::update()` 的 `NOT_FINISHED` 跳过回调；`lb_matter_sync_target()` 无条件发布 + 影子对齐；诊断模式 PRE_UPDATE 拒绝；显式关灯出口；配对窗口需 CHIP 栈锁；WiFi job 必须 `ScheduleWork`；别在 HTTP 任务直接调 CHIP |
| `firmware/main/qr_svg.c/.h` | 设备端 QR 编码（byte 模式、ECC M、v2/v3、mask 0）与 SVG 输出 | 只覆盖当前载荷长度；改 TLV/长度需扩展版本/交错表；RS 生成多项式与格式位 MSB-first 已用 OpenCV 验证；`/api/qr?fmt=json` 用于测试 |
| `firmware/main/wifi_prov.c/.h` | 配网 AP/扫描/加入/监督者、幽灵 AP 不变量、mDNS 网页名/DHCP 主机名、AP 身份推导 | `stop_ap()` 不设条件；`s_ap_active` 认领；boot 预清 AP；GOT_IP 分级关 AP；mDNS 单栈 + delegated hostname + 500 ms 重试；IP 变化先撤再发；SSID/hostname 都由 softAP MAC 后两字节推导 |
| `firmware/components/lb_time/lb_time.c/.h` | SNTP 对时、时区、UTC/本地/太阳时转换 | 时间无效时日光任务不计算；`lb_time_start_sntp_if_online()` 周期调用；不要强依赖 RTC 断电保持 |
| `firmware/components/lb_solar/lb_solar.c/.h` | 纯数学太阳高度/色温曲线 + 自检 | 与 `lb_time`、`lightbar_mix` 配合；无网络也可算（只要时间有效） |
| `firmware/main/solar_policy.c/.h` | 日光跟随任务（60 s），只改 mireds | 手动写色温会 `solar_policy_note_manual_ct()` 关闭 auto；写入经 `lightbar_out_set()` + `lb_matter_sync_target()` |
| `firmware/main/lb_ota.c/.h` | OTA 核心：写备用槽、切换、回滚、URL/网页流式 | `ota_precheck` 拒绝过温/busy 并强制灯灭；启动 `PENDING_VERIFY` 3 s 确认；失败立即回滚；Matter OTA Requestor 走 esp-matter 自带组件 |
| `firmware/main/web_ui.c/.h` | 内置 HTTP 服务器：静态网页 + 全部 REST API（含 `/api/qr`、`/api/pairing`） | 无鉴权/无 TLS；`form_get()` 非破坏解析；新增路由检查 `reg()` 与 `max_uri_handlers`；诊断模式守卫在 `h_light`；配对 API 调 CHIP 前持锁；`/update` 原始字节流；工厂复位先应答再延时执行 |
| `firmware/main/evlog.c/.h` | 64 条 RAM 事件环 + 互斥 | 重启清空；NVS 飞行记录另有 `hist`；不要在这里写 NVS（会改变 Flash 行为）；日志字符串长度 `EVLOG_MSG=56` |
| `firmware/main/web/index.html` | 单页控制台结构（5 页签） | 与 `app.js` 的 id 强耦合；改 id 必须同步 JS；内联主题脚本防闪烁 |
| `firmware/main/web/style.css` | 主题/卡片/开关/图表样式 | 开关绿色规则与深色覆盖顺序；`html[data-theme]` 属性驱动；不要重新只靠 `prefers-color-scheme` |
| `firmware/main/web/app.js` | 页面逻辑：轮询、灯光/配网/OTA/配对/诊断/日志/主题 | 不缓存第二套设备状态；`suppressControl` 防轮询覆盖拖动；`ddPush` 防抖 150 ms；`pollPairing` 与 `api/pairing` 语义同步；修改后必须跑页面验证 |

## 组件/工具/脚本（不在源码树内）

- `firmware/tools/`：本机编译/烧录辅助脚本（不入库）。
- `managed_components/`：由组件管理器生成（不入库）；只有 `espressif__esp_matter`、`espressif__mdns` 等第三方代码，**不要手改**。
- `sdkconfig`：本机生成（不入库），`sdkconfig.defaults` 才是可提交的默认值。

## 常见修改该动哪里

| 想改什么 | 位置 |
|---|---|
| 亮度/S 曲线/混光 | `components/lightbar_mix`、`lightbar_out.c: lightbar_out_apply()` |
| 过温阈值/恢复 | `safety_sm.c: ot_trip_c/ot_clear_c/thermal_poll`；Kconfig `LB_OT_*` |
| 电流上限档位/默认值 | `board_pins.h`（`LB_CODE_*`）、`Kconfig.projbuild`、网页 `cur-sel` |
| 状态灯颜色/静默 | `rgb_status.c`、`web/index.html` 说明页、`web/app.js` |
| 配网热点/主机名 | `wifi_prov.c`（`PROV_AP_PREFIX`、`PROV_HOST_PREFIX`、`ap_identity`） |
| 配对码/窗口 | `app_matter.cpp: lb_matter_setup_code/open_pairing_window`、`web_ui.c` `/api/pairing`、`web/app.js` |
| 网页主题/开关颜色 | `web/style.css`、`index.html` 内联主题脚本、`app.js` theme |
| HTTP API | `web_ui.c` handlers + `docs/HTTP_API.md` + `web/index.html` API 表 |
| 新增硬件版本支持 | `board_pins.h`、`safety_sm.c` 的 `#if CONFIG_LB_REV_NEW`、`web_ui.c` 的 `LB_REV_NAME/LB_REPROBE_SUPPORTED`；**当前板不要打开** |
| 升级 esp-matter/IDF | `idf_component.yml`、`sdkconfig.defaults`、重建后跑 `TESTING.md` 全流程 |
