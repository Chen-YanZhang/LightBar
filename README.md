# LightBar — Matter over Wi-Fi 双色温灯带控制器

基于 **ESP32-C6** 的 Matter 灯带控制器，用两颗 **TI TPS92390** 分别驱动冷/暖两路 LED 灯串，
支持 Matter 调亮度与色温、温湿度传感、日光跟随、板温保护、网页控制台和 OTA 升级。

> 本仓库**只包含源码**。不提供预编译固件，请按下文自行编译。

## 特性

- **Matter over Wi-Fi**（esp-matter），支持 Apple Home / Google Home / Home Assistant 配网与多管理员
- **IP/on-network 配对**（固件不含蓝牙）：出厂固定配对码 + 设备端生成二维码；可在网页打开
  随机临时码的配对窗口，把设备再加入其他生态；同一时刻只有一个配对窗口
- **2 × TPS92390** LED 驱动：U12 暖白 2700 K @ I²C `0x3A`，U4 冷白 5000 K @ `0x3B`
- 每颗驱动 3 路恒流灯串，每路上限 150 mA（`CONFIG_LB_STRINGS_PER_CHIP` 可改，默认 3 串）
- **Hybrid 调光**：亮度走 `DISPLAY_BRT` 寄存器，电流上限走 `LED_CURR_CONFIG`，互不干扰
- **SHT40** 板温/环境温湿度，超温自动关断/恢复
- **日光跟随**：按经纬度与日期计算太阳高度角，映射到色温
- **单颗 WS2812C** 状态指示（网络、配网、故障）；网页可调亮度/常亮开关
- **网页控制台**：概览、OTA、配网、Matter 配对码/二维码、说明、诊断（含独立两路驱动、寄存器读数）
- **按名字访问**：`http://lightbar-XXXX.local/`（`XXXX` = 芯片 MAC 后四位，与热点名一致）
- **串口 CLI**：`lb>` 提示符，可直接读写驱动寄存器
- A/B 双分区 OTA，带校验与自动回滚

## 文档

- [docs/HARDWARE_COMPAT.md](docs/HARDWARE_COMPAT.md) — **当前硬件（PCB3_3）的限制及固件妥协**
  （EN 硬接、无 INT/PG/UVLO、INVSTRING、VINOCP 等；排查"看似 bug"前先看这篇）
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) — 系统架构、启动顺序、安全门禁、Matter 同步规则、配网/mDNS
- [docs/CODE_MAP.md](docs/CODE_MAP.md) — 逐文件职责与修改指南
- [docs/HTTP_API.md](docs/HTTP_API.md) — HTTP 接口与字段语义
- [docs/TESTING.md](docs/TESTING.md) — 构建/OTA/真机验证配方
- [docs/AMOLED_UI_SPEC.md](docs/AMOLED_UI_SPEC.md) — 下一代集成 3.19" AMOLED 屏（262×928）的 UI 与功能设计规格
- [CHANGELOG.md](CHANGELOG.md) — 逐版本变更

## 硬件

| 项目 | 说明 |
|---|---|
| MCU | ESP32-C6-MINI-1U（4 MB Flash） |
| LED 驱动 | 2 × TPS92390（I²C，`0x3A` / `0x3B`）；当前板 EN 硬接 VDD33，详见硬件限制文档 |
| 灯串 | 3 串 / 每颗驱动，每串上限 150 mA |
| 供电 | USB-PD 20 V（CH224K；当前板 CFG 悬空按默认档） |
| 传感器 | SHT40（I²C 0x44，AD1F 版本） |
| 状态灯 | WS2812C，DIN = IO15 |

引脚定义见 [`firmware/main/board_pins.h`](firmware/main/board_pins.h)。当前板只使用其中一部分：
EN 硬接 VDD33、PWM 硬接 GND、INT/PG/UVLO/VBUS-ADC 未接；带 `CONFIG_LB_REV_NEW` 的引脚宏是后续硬件预留，当前板必须
保持 `CONFIG_LB_REV_NEW=n`。

> ⚠️ **当前硬件已知限制（不是固件 bug）**：EN 硬接导致 `ALL_LED_FAULT` 锁存/串禁用只能断电清除；
> 两路共用 `VSENSE_P` 采样网络导致高亮度/两路同时阶跃时可能误报 `VINOCP`；UVLO 悬空导致输入欠压
> 保护失效；OUT4 悬空导致每次上电 `INVSTRING` 置位。完整清单与代码应对见
> [docs/HARDWARE_COMPAT.md](docs/HARDWARE_COMPAT.md)。

## 目录结构

```
docs/                     项目文档（架构、硬件限制、代码地图、API、验证手册）
firmware/
├── main/                 应用层
│   ├── app_main.c        启动流程
│   ├── app_matter.cpp    Matter 数据模型、属性同步、配对窗口、二维码载荷
│   ├── safety_sm.c       安全状态机（过温、故障、恢复）、NVS 飞行记录、串口 CLI
│   ├── lightbar_out.c    亮度/色温 → 寄存器映射、诊断驱动
│   ├── solar_policy.c    日光跟随策略
│   ├── tps_bus.c         I²C 总线与驱动访问
│   ├── tps_selftest.c    驱动寄存器自检（CLI m1）
│   ├── rgb_status.c      WS2812 状态灯
│   ├── wifi_prov.c       Wi-Fi 配网、AP 不变量、mDNS/DHCP 名字
│   ├── lb_ota.c          OTA（网页 / CLI / 回滚）
│   ├── web_ui.c          内置 HTTP 服务与 REST API
│   ├── qr_svg.c          设备端 Matter 二维码（SVG）
│   ├── evlog.c           事件环形日志（RAM）
│   ├── board_pins.h      引脚/地址/电流常量（当前板 + 后续硬件预留）
│   ├── chip_project_config.h  Matter 身份字符串与 nn/dt
│   └── web/              前端（HTML/CSS/JS，编译时嵌入固件）
├── components/
│   ├── tps92390/         TPS92390 寄存器驱动
│   ├── lightbar_mix/     色温混合算法
│   ├── sht41/            SHT4x 温湿度驱动
│   ├── ws2812/           WS2812C 驱动
│   ├── lb_solar/         太阳位置/色温计算
│   └── lb_time/          SNTP 对时/时区
├── sdkconfig.defaults    Kconfig 默认值
├── partitions.csv        分区表
└── version.txt           版本号（编译进 app descriptor）
```

## 编译

需要 **ESP-IDF v6.1**（`esp_matter ~1.6` 由 component manager 自动拉取，首次编译会下载，
约需十几分钟）。

```bash
# 1. 安装并激活 ESP-IDF v6.1
#    https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32c6/get-started/

# 2. 编译
cd firmware
idf.py set-target esp32c6
idf.py build
```

首次 `idf.py build` 会通过 `main/idf_component.yml` 下载 esp-matter 及其依赖。
构建产物在 `firmware/build/lightbar.bin`。

### 主要 Kconfig 选项

| 选项 | 默认 | 说明 |
|---|---|---|
| `CONFIG_LB_STRINGS_PER_CHIP` | 3 | 每颗驱动接的灯串数（当前板 3；OUT4 未用） |
| `CONFIG_LB_REV_NEW` | n | 后续硬件版本的特性开关（当前板**必须保持 n**） |
| `CONFIG_LB_BOOT_SELFTEST` | n | 上电写寄存器自检（默认关；CLI `m1` 可跑） |
| `CONFIG_LB_WS2812_ENABLE` | y | 单颗 WS2812 状态灯 |
| `CONFIG_LB_SUN_LAT` / `LB_SUN_LON` | 47.0 / 8.0 | 日光跟随经纬度（x10） |

`idf.py menuconfig` → `LightBar`。更多说明见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

## 烧录与升级

**首次烧录（串口）**

```bash
idf.py -p COM4 flash
```

**后续升级（网页 OTA）**

```bash
curl -X POST --data-binary "@build/lightbar.bin" http://<设备IP>/update
```

或打开 `http://<设备IP>/` → 更新标签页上传。设备写入备用分区、校验、重启，
新固件启动失败会自动回滚。

## 配网

首次上电设备进入配网模式，串口日志会打印 Matter 手动配对码和二维码载荷（`setup QR: MT:...`）。
也可以在网页控制台「网络设置」里直接填入 SSID/密码。

配网热点名为 `LightBar-ES-XXXX`（开放网络），`XXXX` 为芯片 MAC 后两字节。
配网完成后设备在局域网内可用 **`http://lightbar-XXXX.local/`** 访问（`XXXX` 同上，
与热点名一致），无需记 IP；同一网络下多台设备各自独立命名。该名字同时作为 DHCP
主机名上报，支持本地 DNS 的路由器可直接解析 `lightbar-XXXX`。

### Matter 配对与多生态

- 网页「配网」页的「Matter 配对码」显示出厂固定码 + 设备端生成的二维码；
- 要把已加入的设备再添加到第二个生态（Apple 家庭 / 另一个 HA 等），点「添加其他生态(随机码,10 分钟)」：
  设备本地生成随机 27-bit passcode + discriminator + salt（`Enhanced Commissioning Window`），
  页面显示本次临时码/二维码；过期作废；
- 同一时刻只能存在一个配对窗口。若窗口已由其他生态（如 HA）打开，本页会提示使用对方界面显示的
  配对码，此时无法从设备页打开第二个窗口；
- 固件**不含蓝牙**，配对/发现仅走 IP/on-network；iOS 是否能仅靠 IP 加入需按实际版本验证。

如需打印二维码：

```bash
# 串口日志中查找 "Manual pairing code" 或 "SetupQRCode"
idf.py -p COM4 monitor
```

## HTTP API

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/` `/style.css` `/app.js` | 内置控制台（编译时嵌入） |
| GET | `/api/status` | 版本、状态机、板温、IP、灯光/影子/数据模型读数、状态灯、诊断模式 |
| GET | `/api/diag` | 寄存器读数、故障历史、NVS 统计 |
| GET | `/api/log` | RAM 事件环形日志（重启清空） |
| GET | `/api/scan[?start=1]` | 扫描附近 Wi-Fi |
| GET/POST | `/api/prov` | 配网状态 / 提交 `ssid=&pass=` |
| GET | `/api/qr[?fmt=json]` | Matter 配对二维码（SVG）或矩阵 JSON |
| GET/POST | `/api/pairing` | 配对窗口状态 / `action=open|close`（设备端随机临时码） |
| POST | `/api/light` | `on/level/mireds`（诊断模式中普通命令被忽略） |
| POST | `/api/auto` | 日光跟随开关 |
| POST | `/api/cap` `/api/cur` `/api/tune` `/api/led` | 亮度上限 / 电流上限 / 调音 / 状态灯设置 |
| POST | `/api/diagdrive` | 诊断模式独立驱动两路 |
| POST | `/api/strings/reprobe` | 重新检测灯串（当前板需断电，返回不支持） |
| POST | `/api/factory_reset` | `confirm=yes` 恢复出厂并重启 |
| POST | `/update` | OTA 固件上传（原始字节流） |

完整字段与语义见 [docs/HTTP_API.md](docs/HTTP_API.md)。

## 版本历史

当前版本：**0.9.4**。逐版本变更见 [CHANGELOG.md](CHANGELOG.md)。

| 版本 | 日期 | 主要变更 |
|---|---|---|
| 0.9.4 | 2026-12-24 | 诊断模式优先级（保留关灯出口）、NVS 统计、文档/注释补齐 |
| 0.9.3 | 2026-12-24 | 诊断模式不再被 App 灯光命令关闭 |
| 0.9.2 | 2026-12-24 | 无条件发布 Matter 属性，修复重启后灯自己亮/HA 亮度偏差 |
| 0.9.1 | 2026-12-24 | 属性影子发布后对齐，修复旧影子导致的错误点亮 |
| 0.9.0 | 2026-12-13 | 配对卡片改版、随机临时码配对窗口、设备端二维码；BLE 因体积放弃 |
| 0.8.14 | 2026-12-13 | 设备端二维码端点 |
| 0.8.13 | 2026-12-13 | 深色模式开关绿色修复 |
| 0.8.12 | 2026-12-13 | 色温属性类型修正（非 nullable uint16） |
| 0.8.11 | 2026-12-13 | CurrentLevel 发布修复（nullable uint8）；发布错误检查 |
| 0.8.10 | 2026-12-13 | Matter 数据模型直读诊断字段 |
| 0.8.9 | 2026-12-13 | 启动时播种影子/kServerReady 同步 |
| 0.8.8 | 2026-12-13 | iOS 绿色开关；`/api/status.matter` 影子读数 |
| 0.8.7 | 2026-12-13 | 状态徽章显示实际 Host；概览「mDNS 名字」 |
| 0.8.6 | 2026-12-13 | mDNS/HTTP 稳定性加固；IP 变化 goodbye 重发布 |
| 0.8.5 | 2026-12-12 | 支持 `lightbar-XXXX.local` 名字访问，DHCP 主机名同步 |
| 0.8.4 | 2026-11-20 | 配网热点恢复开放网络 |
| 0.8.3 | 2026-11-20 | 配对码发现能力改为 IP 网络；广播节点名与设备类型 |
| 0.8.2 | 2026-11-14 | 网页白天/黑夜主题开关 |
| 0.8.1 | 2026-11-14 | 状态灯「常亮」开关 |
| 0.8.0 | 2026-11-13 | 修复幽灵热点；品牌名统一 LightBar |

## ⚠️ 安全与认证声明

1. **VID/PID 是测试值**（`0xFFF1` / `0x8000`），固件使用 esp-matter 的**测试 DAC**。
   仅可用于开发与自用，**不可用于量产或销售**。商用需加入 CSA 联盟、取得分配的
   VID/PID 与认证证书。
2. **配对码是固定的**：出厂 PIN `20202021`、discriminator `3840`（Espressif 测试默认值），
   **所有设备相同**，不是每台唯一。临时配对窗口的随机码只在该窗口有效；DIY 自用可接受，
   不要把它当作供应链级安全。
3. **`/update` 接口没有密码**，网页控制台与 OTA 均为明文 HTTP、无鉴权、无 TLS。
   设备所在局域网内任何人都能控制灯具或刷入固件。请勿部署在不可信网络。
4. 配网热点 `LightBar-ES-XXXX` 是**开放网络**。它在两种情况下出现：首次配网；已有 Wi-Fi 凭据但开机
   45 秒内连不上路由器（这样在家里 Wi-Fi 故障或改名后，不用恢复出厂就能重新填写账号密码）。连上路由器后 AP 关闭，
   设备只留在 Wi-Fi 局域网中。仍有路由器的访客网络/隔离、IPv6 入站等边界问题。
5. 固件无蓝牙；没有 secure boot / 镜像签名（仅 esp_ota 校验与启动失败回滚）。

## 已知问题 / 硬件限制

- **当前板 EN 硬接 VDD33**：`ALL_LED_FAULT` 锁存或灯串被禁用后，软件无法复位驱动，「重新检测灯串」
  只会提示断电；必须拔插 USB-C（VBUS）才能清除。详见 [docs/HARDWARE_COMPAT.md](docs/HARDWARE_COMPAT.md)。
- 两通道同时大幅变化时，高开关频率那路可能触发 `VINOCP` 保护循环（硬件共享采样网络所致）；
  当前板固件只检测/报告（`chips[].stuck`）并提示断电，不做软件降额。
- UVLO 引脚悬空 → 输入欠压保护失效；PD 的 PG 未接 MCU → 固件无法确认 20 V 协商；
  OUT4 悬空 → 每次上电 `INVSTRING` 置位（正常现象）。
- 日光跟随依赖 SNTP 对时，断网时回退到上次同步的时间；手动写色温会退出跟随。
- `Mode Select` cluster 需要 Matter 控制器重新 interview 才会出现（用于显示/切换诊断模式）。
- 无蓝牙；Apple Home 的 IP/on-network 配对路径需按实际 iOS 版本验证。
- Windows 首次解析 `.local` 可能需 1–3 s（mDNS 客户端行为）；Android 系统无 mDNS，需路由器本地 DNS 或 IP。
- `NVS` 持久化关键日志**尚未实现**（当前只有启动飞行记录 `hist` 在 NVS；`/api/log` 重启清空）。
- 4 MB Flash 的 app 槽已占约 95%，新功能需先评估体积；不支持通过 OTA 改分区表。

## 许可证

[MIT](LICENSE)

本项目链接的 ESP-IDF 与 esp-matter 使用 Apache-2.0，与 MIT 兼容。
