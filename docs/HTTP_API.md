# HTTP API

所有接口由设备内置 HTTP 服务器（端口 80）提供，**无认证、无 TLS**，仅供可信局域网使用。
所有 `POST` 只做一项来源检查：请求带 `Origin` 头时，它的主机必须和 `Host` 头一致，否则回 `403`
（挡住别的网页跨站提交）；不带 `Origin` 的请求（curl、脚本、Home Assistant）不受影响。这不是认证。
请求体均为 `application/x-www-form-urlencoded`（`/update` 除外，它是原始二进制流）。
响应均为 UTF-8 JSON，除非特别说明。所有 `GET /api/*` 响应带 `Cache-Control: no-store`。

> 当前设备的地址示例：`http://lightbar-0609.local/`（mDNS）、`http://lightbar-0609/`（路由器本地 DNS）、
> 或固定 IP。`curl` 示例中 `$BASE` 代表 `http://<设备地址>`。

## 页面与静态资源

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/` | `index.html`（单页控制台，编译时嵌入固件） |
| GET | `/style.css` | 样式表（嵌入） |
| GET | `/app.js` | 前端脚本（嵌入） |

## 状态 / 诊断 / 日志

### `GET /api/status`

一次返回概览、灯光、Matter 影子、网络、硬件、诊断模式等全部状态（页面每 2 s 轮询）。
实测示例（0.9.4）：

```json
{"version":"0.9.4","build":"Dec 24 2026 20:01:09","state":"ARM_OK","temp":32.34,"temp_valid":1,
 "heap":188528,"uptime":1190,"ota_busy":0,"pending":0,"overtemp":0,"gate":1,
 "slot":"ota_1","slot_addr":"0x200000","next":"ota_0","next_addr":"0x020000",
 "light":{"on":0,"level":200,"mireds":370},
 "auto":{"on":0,"mireds":0,"elev":0.0},
 "fsm":[16,16],"driver":"ok","level_cap":254,"current_code":3840,"chips_ack":2,
 "ip":"192.168.1.235","ap_active":0,"commissioned":1,"led_brightness":25,"led_quiet":1,
 "hostname":"lightbar-0609","url":"http://lightbar-0609.local/","host":"192.168.1.235",
 "matter":{"on":0,"level":200,"mireds":370,"db_on":0,"db_level":200,"db_mireds":370},
 "strings":{"n":3,"warm":{"fault":0,"kind":0},"cold":{"fault":0,"kind":0}},
 "reprobe":0,"rev":"PCB3_3",
 "hw":{"warm":{"mode":5,"strings":3,"boost_khz":200,"pwm_hz":19531,"invstring":1},
       "cold":{"mode":1,"strings":3,"boost_khz":1818,"pwm_hz":19531,"invstring":1}},
 "diag":{"on":0,"warm":0,"cold":0},
 "chips":[{"fsm":16,"stuck":0,"want":0},{"fsm":16,"stuck":0,"want":0}]}
```

关键字段：

| 字段 | 含义 |
|---|---|
| `version` / `build` | 固件版本（`version.txt`）与编译时间（app descriptor） |
| `state` | 安全状态机：`BOOT` / `NOCHIPS` / `DISARMED` / `BLOCKED_CRCERR` / `FAULT_LOCKOUT` / `ARM_OK` |
| `gate` | 安全门禁是否打开（1=允许输出写入）。当前板 EN 硬接，`gate=1` 仅表示软件允许写 BRT |
| `temp` / `temp_valid` / `overtemp` | SHT40 板温（°C）/ 读数有效 / 过温锁存状态 |
| `heap` / `uptime` | 内部堆空闲字节 / 运行秒数 |
| `ota_busy` / `pending` | OTA 进行中 / 当前镜像是否 PENDING_VERIFY |
| `slot` / `slot_addr` / `next` / `next_addr` | 运行槽与下次 OTA 目标槽 |
| `light` | **目标**：`on`(0/1), `level`(0..254), `mireds`（色温） |
| `auto` | 日光跟随：`on`、计算出的 `mireds`、太阳高度 `elev` |
| `fsm` | 两颗 TPS92390 的 `FSM_DIAGNOSTICS`（掩码 0x1F；0x10=NORMAL，0x13=ALL_LED_FAULT 锁存） |
| `driver` | 摘要：`ok` / `recovering`(0x12) / `stuck` / `latched`(0x13) |
| `level_cap` | 亮度上限（8..254），持久化 |
| `current_code` | 当前每串电流码（12 位，`0xF00`≈150 mA） |
| `chips_ack` | I²C 应答的驱动数量（0..2） |
| `ip` / `ap_active` / `commissioned` | 站点 IP / 配网 AP 是否开启 / 是否已加入至少一个 fabric |
| `led_brightness` / `led_quiet` | 状态灯亮度（0..255）/ 静默模式（1=正常运行不亮） |
| `hostname` / `url` | 设备 LAN 名字（如 `lightbar-0609`）与建议 URL（`http://lightbar-0609.local/`） |
| `host` | **本次请求**的 HTTP `Host` 头（页面右上角徽章显示它；`unknown` 表示没取到） |
| `matter` | `on/level/mireds` = 固件影子（最近发布的属性值）；`db_*` = 直接从 Matter 数据模型读出的值。正常应与 `light` 一致；用于排查 HA 不同步 |
| `strings` | 每颗芯片被驱动禁用的串位掩码 `fault`（bit0..2）与故障类型 `kind`（1=OPEN, 2=SHORT, 4=SHORT-TO-GND；可组合）。`fault=7` 表示三串全被禁用 |
| `reprobe` | 是否支持软件重探测（当前板 PCB3_3=0；`CONFIG_LB_REV_NEW` 时=1） |
| `rev` | 硬件版本名（PCB3_3） |
| `hw.warm/cold` | `1Eh` 解码：`mode`（MODE_SEL）、`strings`、`boost_khz`、`pwm_hz`、`invstring`（bit12，当前板预期=1） |
| `diag` | 诊断模式：`on`、`warm`/`cold` 百分比 |
| `chips[]` | 每颗芯片：`fsm`、`stuck`（请求亮但≥3 s 非 NORMAL）、`want`（该路是否被要求亮） |

### `GET /api/diag`

详细诊断：寄存器快照、调音参数、启动/故障历史、NVS 使用统计。顶层字段：

`version, build, running, running_addr, next, next_addr, uptime, heap, heap_min, heap_block,
temp, temp_valid, state, overtemp, crit_events, boots, boot_crcerr, light, current_code, ip,
rssi, commissioned, nvs, regs, tune, stacks, hist`

- `regs.warm/cold`：`00h..1Eh` 的寄存器十六进制值（见 `tps92390.h` 寄存器表）；
- `tune`：`slope,dither,ss_range,ss_mod,ss_pseudo,uc1`；
- `stacks`：各核心任务的栈统计（字节），键为 `lmon/lcli/solar/httpd/matter`，每项含
  `{"total":<总量>,"free":<当前余量>,"min":<开机以来最低余量>}`（`free`/`min` 为 0 表示尚未捕获句柄）；
  `monitor_task` 每 60 s 检查一次 `min`，低于 512 B 时记录 `evlog("sys", "low stack ...")`；
- `hist`：最近最多 8 条启动/故障记录（NVS 飞行记录，24 条环）：
  `{"reason":"POWERON|SOFTWARE|...","flags":3,"warm":"SUP/BOOST/LED","cold":"..."}`；
- `nvs`：`{"ok":1,"used":452,"free":1564,"total":2016,"ns":9}`（32 B/条，`used+free≈total`）。

### `GET /api/log`

内存事件环形缓冲（64 条，重启清空），按时间顺序（旧→新）：

```json
{"events":[{"t":50,"tag":"boot","msg":"reset_reason=1 version=0.9.4"}, ...]}
```

`t` 为启动后毫秒；`tag` 常见：`boot/wifi/prov/matter/light/sm/led/sun/ota/web/cli/ev`。
**注意**：这不是持久化日志；重启前的 RAM 日志会丢（NVS 飞行记录只保存每次启动的驱动快照 `hist`）。

## 灯光与配置

### `POST /api/light`

表单：`on=0|1`（省略=保持）、`level=1..254`（省略=保持）、`mireds=200..370`（省略=保持色温；
省略 `mireds` 不会取消日光跟随；显式给 `mireds` 会退出日光跟随）。

- 成功/门禁打开：`{"applied":1,"reason":"","on":1,"level":200,"mireds":370,"auto":0}`；
- 门禁关闭：`applied:0`，`reason` 为 `"safety gate closed"` 或 `"overtemperature"`（目标仍会被保存）；
- **诊断模式开启时**：普通命令被忽略，返回 `{"applied":0,"reason":"diagnostic mode active",...}`；
  `on=0` 是例外：退出诊断并关灯（保留原目标亮度/色温）。

### `POST /api/auto`

表单：`on=0|1`（省略=切换）。返回当前 `{"auto":0|1,"mireds":<上次计算>,"elev":<度>,"target_mireds":<目标>}`。
关闭后保持当前色温；打开后立即按太阳高度计算并应用（需要时间有效）。

### `POST /api/cap`

表单 `level=8..254`。设置并持久化亮度上限（`applied` 即时套用）。响应 `{"level_cap":254}`。

### `POST /api/tune`

表单任意子集：`slope=0..7`、`dither=0|1`、`ss_range`、`ss_mod`、`ss_pseudo`（扩频参数）。
写 USER_CONFIG1 参数并持久化。响应 `{"ok":1,"slope":5,"dither":0,"ss_range":2,"ss_mod":0,
"ss_pseudo":0,"uc1":"0x0AA3"}`。

### `POST /api/cur`

表单 `level=0x10..0xFF`（8 位；实际电流码 = `level<<4`，夹到 `LB_LED_CURRENT_MAX`=150 mA）。
响应 `{"level":240,"code":3840,"ma":150.1,"max_level":240,"max_ma":150.1}`。持久化。

### `POST /api/led`

表单 `brightness=0..255` 和/或 `quiet=0|1`。静默模式=1 时正常运行（白色常亮）不亮，事件照常。
立即重绘并持久化（`ledb`/`ledq`）。响应 `{"brightness":25,"quiet":1}`。

### `POST /api/diagdrive`

表单任意子集：`on=0|1`、`warm=0..100`、`cold=0..100`。诊断模式：绕过混光，按百分比独立驱动两颗芯片；
不持久化，重启退出；仍受安全门禁/过温约束。响应 `{"on":1,"warm":60,"cold":20,"gate":1}`。
诊断模式期间普通灯光命令被忽略（见上）。

### `POST /api/strings/reprobe`

尝试重新探测灯串（需要驱动 EN 可控）。当前板返回
`{"ok":0,"reason":"EN hardwired on this board - power cycle VBUS"}`；后续硬件版本（`CONFIG_LB_REV_NEW`）
才支持软件复位。

## 配网

### `GET /api/scan[?start=1]`

带 `start=1` 启动异步扫描；轮询本接口获取结果：
`{"scanning":0,"error":"ESP_OK","nets":[{"ssid":"...","rssi":-52,"secure":1}, ...]}`（最多 16 条，
SSID 的引号/反斜杠已转义；扫描最长约 7 s）。

### `GET /api/prov`

```json
{"state":"idle","ap_active":0,"ap_ssid":"LightBar-ES-0609","ip":"192.168.1.235",
 "hostname":"lightbar-0609","url":"http://lightbar-0609.local/","host":"lightbar-0609",
 "has_ip":1,"manual_code":"34970112332","qr":"MT:Y.K90AFN00KA0648G00","commissioned":1}
```

- `state`：`idle`（有凭据等 IP）/ `ap`（配网热点）/ `connecting` / `connected` / `failed`；
- `manual_code`/`qr`：**出厂固定配对码**（始终来自 `lb_matter_setup_code()`）；本设备临时随机码不在
  这个接口里，而在 `/api/pairing` 与 `/api/qr`（见下）；
- `host`：本次请求的 Host 头（用于页面显示当前用哪个名字访问）。

### `POST /api/prov`

表单 `ssid=<SSID>&pass=<password>`（`pass` 可空，开放网络）。返回 `OK`（200）或 400/409。
设备通过 Matter 的 `ConnectWiFiNetwork` 存凭据并连接；页面轮询 `/api/prov` 看 `state`。
连接期间 AP 可能保留给网页展示结果，拿 IP 后约 15 s 关闭。

## Matter 配对（二维码与临时随机码）

### `GET /api/qr[?fmt=json]`

- 默认：`image/svg+xml`，设备端生成的二维码（当前有效配对载荷：本设备窗口打开时=临时码，否则=出厂码）；
- `?fmt=json`：`{"payload":"MT:...","size":25,"rows":["0101...", ...]}`（0/1 模块矩阵，供测试脚本用 OpenCV 解码校验）。

### `GET /api/pairing`

```json
{"open":0,"ours":0,"remaining":0,"manual":"34970112332","qr":"MT:Y.K90AFN00KA0648G00","commissioned":1}
```

- `open`：配对窗口是否打开；`ours`：是否**本设备**打开的（知道临时码）；
- `ours=1` 时 `manual`/`qr` 为本次随机临时码；`ours=0 & open=1` 表示由其他生态打开，本页看不到对方临时码；
- `remaining`：本设备窗口剩余秒数（对方窗口时为 0，因为设备不知道剩余时间）。

### `POST /api/pairing`

表单 `action=open`（可选 `secs=180..900`，默认 600）或 `action=close`。

- 打开成功：`{"ok":1,"manual":"05435045629","qr":"MT:Y.K90YDA13J5JA11M10","remaining":600}`；
  设备随机生成 passcode/discriminator/salt → PBKDF2 → SPAKE2+ verifier → Enhanced Commissioning Window；
- 已有窗口（本设备或别的生态打开的）：`{"ok":0,"err":"busy"}` → 页面提示使用对方界面显示的配对码；
- 关闭：`{"ok":1,"open":0}`。

## 恢复出厂、OTA

### `POST /api/factory_reset`

表单 `confirm=yes`（否则 400）。先回 `{"ok":1,"msg":"resetting"}`，约 800 ms 后执行：
灯灭、`lcap/tune/lt_*/cur` 从 `lb` NVS 删除、`esp_matter::factory_reset()`（Matter fabric/凭证 + Wi-Fi 凭据，
重启）；**`hist`（故障历史）与状态灯设置保留**。重启后无 Wi-Fi 凭据 → 开配网 AP。

### `POST /update`

请求体是 **原始 `.bin` 字节流**（不是 multipart）。成功回 `OK` 后切换槽并重启；失败/超时返回 400/408/409/500。
示例：

```bash
curl.exe -X POST --data-binary "@build\lightbar.bin" http://$BASE/update
```

限制：过温或 OTA 忙会 409；整个写 Flash 期间灯灭（`lb_ota` 强制 inhibit + emergency off）；
上传卡住约 10 次 recv timeout 会 408 并释放槽；写入成功但新镜像启动自检失败会自动回滚（bootloader +
`lb_ota_mark_valid`）。

## 错误约定

- 参数缺失/格式错：HTTP 400 + 纯文本（如 `bad body`、`missing ssid`、`send confirm=yes`）；
- 忙/拒绝：HTTP 409（`cannot start join`、`refused: overtemperature, busy, or no spare slot`）；
- 内部错误：HTTP 500；`/api/*` 的 JSON 接口通常仍返回 200 + `applied:0` 或 `ok:0`，以 JSON 字段为准。

## 串口 CLI（供调试，不属 HTTP）

USB-Serial-JTAG 上 `lb>`；`help` 列出：`st hist clr m1 diag regs probe ledclr sn ot ota ver wifi ip prov
webtest out set cur slope ss dd factory sens rgb sun time auto`。详见 `safety_sm.c: cmd_help` /
`docs/TESTING.md`。
