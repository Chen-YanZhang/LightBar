# LightBar firmware

CCT 环形灯固件（ESP32-C6 + 2×TPS92390 + Matter over Wi-Fi）。

- 当前版本：见 `version.txt`（0.9.4）；构建产物 `build/lightbar.bin`
- 架构与代码地图：[../docs/ARCHITECTURE.md](../docs/ARCHITECTURE.md)、[../docs/CODE_MAP.md](../docs/CODE_MAP.md)
- **硬件限制与固件妥协（先读）**：[../docs/HARDWARE_COMPAT.md](../docs/HARDWARE_COMPAT.md)
- HTTP 接口：[../docs/HTTP_API.md](../docs/HTTP_API.md)；构建/OTA/验证：[../docs/TESTING.md](../docs/TESTING.md)

## 构建

```powershell
. $env:IDF_PATH\export.ps1  # 先激活 ESP-IDF v6.1 环境
idf.py set-target esp32c6   # 仅首次
idf.py build                # 产物 build\lightbar.bin
```

依赖：`espressif/esp_matter ~1.6`（managed_components 由组件管理器拉取）。首次构建较慢。

## 升级

- 网页：浏览器打开 `http://<ip>/`（或 `http://lightbar-XXXX.local/`），上传 `build\lightbar.bin`
  （`POST /update`，原始字节流）。
- 串口 CLI：`ota http://<pc>:8000/lightbar.bin`（后台任务）。
- Matter OTA Requestor（cluster 0x0019）已启用。
- 新镜像启动后必须通过 `lb_mix` / `lb_solar` 自检且至少一颗驱动 ACK，否则立即回滚。
- 当前 app 约占 OTA 槽 95%（1.87 MB / 1.875 MB）：加功能前先看 `build/lightbar.bin` 大小；
  4 MB 分区表不能通过 OTA 调整。

## 关键设计约束

- **当前板（PCB3_3）EN 硬接 VDD33**：软件无法关断/复位 TPS92390；`ALL_LED_FAULT` 锁存、灯串禁用
  只能断 VBUS 清除（页面「重新检测灯串」会提示不支持）。`CONFIG_LB_REV_NEW` 只为后续硬件准备，
  **当前板必须保持 n**。详见 `docs/HARDWARE_COMPAT.md`。
- **Hybrid 调光**：亮度只走 `DISPLAY_BRT`（BRT_MODE=2，200 ms sloper）；`LED_CURR_CONFIG` 是每串
  电流上限（默认 `0xF00` ≈ 150 mA），每颗芯片配置一次。MODE 电阻已返修为 Hybrid（1Eh MODE_SEL=5/1）。
- 驱动由 VBUS 供电、寄存器跨 MCU 复位保持：`safety_sm_recorder_boot()` 记录原始状态后**立即写
  BRT=0**；启动默认不跑寄存器自检（`CONFIG_LB_BOOT_SELFTEST=n`，CLI `m1` 按需跑）。
- 监视任务每秒比对 `USER_CONFIG1`，芯片掉电/复位（POR/brownout）会识别并自动重配置。
- 当前板 `VINOCP` 由采样网络问题导致误报 → 固件只记录（log-only），并用 `chips[].stuck` 报告
  故障恢复循环；不会自动降额/斜坡。
- **Matter 属性同步**：CurrentLevel 是 nullable uint8、CT 是非 nullable uint16；`lb_matter_sync_target()`
  无条件发布三个属性并对齐影子（不要改回"影子不同才发布"）；诊断模式开启时普通灯光命令被拒绝，
  仅显式关灯可退出（详见 `docs/ARCHITECTURE.md` §5）。
- 配网热点 `LightBar-ES-XXXX` 为开放网络；设备防火墙/AP 不变量见 `wifi_prov.c` 与 `docs/ARCHITECTURE.md` §6。
- 无蓝牙（固件体积不够）；Matter 只走 IP/on-network。

## 串口 CLI

`st hist clr m1 diag regs probe ledclr sn ot [degC] ota <url> ver wifi <ssid> <pass> ip prov [ap|clear]
webtest [post] [path] [body] out set <0|1> <0-254> [mireds] cur [hex] slope <0-7> [dither] ss <range> <mod>
[pseudo] dd <0|1> [warm%] [cold%] factory confirm sens rgb <r> <g> <b> sun [day] [hour] time [epoch]
auto <0|1> help`

（`help` 为准确列表；编辑日志见 `evlog` 与 `/api/log`。）
