# 构建、OTA 与验证手册

> 本项目的工作约定：**改完代码要真编译、真 OTA、真读回验证**，不能只看代码或串口日志。
> 本文件给出可复现的步骤；具体 IP/COM 口按现场替换（当前台架设备示例：`192.168.1.235` / `lightbar-0609.local` / `COM4`）。

## 1. 构建

### 标准方式（仓库内可复现）

```bash
# ESP-IDF v6.1 环境已激活（export.ps1 / export.sh）
cd firmware
idf.py set-target esp32c6     # 仅首次，会生成 sdkconfig
idf.py build
```

产物：`firmware/build/lightbar.bin`。首次构建由 `main/idf_component.yml` 拉取 `espressif/esp_matter ~1.6`
（约十几分钟，之后增量构建约 1–5 分钟）。

### 本机开发环境的包装脚本（不在仓库内）

台架机器上通过 `firmware/tools/build_bg.ps1` 在后台跑 `idf.py build`，日志写到
`firmware/m41_build_log.txt`，以 `=== build start <时间> ===` / `=== build exit 0 ===` 为准。
`idf.py` 的 stderr 可能带 "NativeCommandError" 噪声，判断成功只看 exit marker。

### 关注构建账本

```powershell
# Flash 占用（OTA 槽 0x1E0000 = 1,966,080 B）
(Get-Item firmware\build\lightbar.bin).Length
# 静态 RAM / 各组件
python C:\esp\v6.1\esp-idf\tools\idf_size.py firmware\build\lightbar.map
python C:\esp\v6.1\esp-idf\tools\idf_size.py --archives firmware\build\lightbar.map
```

- 当前（0.9.4）：app **1,870,864 B / 1,966,080 B ≈ 95.2%**，余量约 95 KB；
- DIRAM 静态约 208 KB / 452 KB（46%）；运行时堆最低 ~150 KB；
- **加功能前先算体积**：蓝牙（BT + CHIPoBLE）实测到 ~2.25 MB，装不进 1.875 MB 槽，因此未启用。
- 内嵌网页（index.html + style.css + app.js）约 84 KB，纯文本；gzip 可省约 57 KB（尚未实现）。

## 2. 烧录与 OTA

### 首次/救砖：串口

```bash
idf.py -p COM4 flash          # 或 esptool.py --chip esp32c6 write_flash ...
```

当前板只有原生 USB-Serial-JTAG（COM4）；烧录/串口日志共用该口。改分区表必须走这条路径（OTA 不更新分区表）。

### 网页 OTA（推荐）

```bash
curl.exe -s -m 90 -X POST --data-binary "@firmware\build\lightbar.bin" http://192.168.1.235/update
# 返回 OK；约 30 s 后设备在新槽启动
```

页面「更新」页上传同一文件；状态看 `/api/status` 的 `slot`/`slot_addr`/`next`/`pending`/`build`。
上传期间灯被强制关闭（`lb_ota` 的 inhibit + emergency off），过温或忙时 409。

### 其他入口

- 串口 CLI：`ota http://<pc>:8000/lightbar.bin`（后台任务，流式）；
- Matter OTA Requestor（cluster 0x0019）已启用；HA 的 Matter 集成可在开发者模式下推送镜像（未在本轮验证）。
- 新镜像启动后：`lb_mix`/`lb_solar` 自检 + 至少一颗驱动 ACK + Matter 和 HTTP 服务器都启动成功才
  `boot_ok`；否则 `lb_ota_mark_valid(false)`
  立即回滚。SHT4x 失败不算回滚条件。

### 版本规则

- `firmware/version.txt` 是唯一版本来源（编译进 app descriptor → `/api/status.version`）；
- 不要复用已用过的版本号；功能变更递增；**注释/文档-only 可保持版本不变**；
- `sdkconfig` 是构建产物，不入库；`sdkconfig.defaults` 才是可提交的默认值。

## 3. 每次 OTA 后的最小核对

```powershell
$s = curl.exe -s http://192.168.1.235/api/status | ConvertFrom-Json
$s | Select-Object version,build,state,gate,slot,slot_addr,next,pending,heap,uptime
$d = curl.exe -s http://192.168.1.235/api/diag | ConvertFrom-Json
$d.regs.warm; $d.regs.cold; $d.nvs
(($s.light | ConvertTo-Json -Compress)); ($s.matter | ConvertTo-Json -Compress)
```

- `version`/`build` 与刚烧的 bin 一致，`pending=0`（若 `pending=1` 表示仍在 3 s 确认窗口内）；
- `state=ARM_OK`、`gate=1`、`chips_ack=2`（或至少 1）；
- `light`、`matter`（影子）、`matter.db_*`（数据模型）三者一致；
- `/api/log` 尾部有 `boot: reset_reason=... version=...` 和本次预期事件；
- 如果刚做过配置修改，确认 NVS 已写入（如 `light: saved to NVS` 或直接重启后仍保持）。

## 4. 关键功能验证配方

### 4.1 Matter / 网页 / Apple Home 灯光同步

目标：三处读数一致（`light` = 物理目标，`matter.*` = 影子，`matter.db_*` = Matter 数据模型）。

```powershell
# 在网页概览改亮度/色温/开关，或让 HA/Apple 改，然后立刻读：
$s = curl.exe -s http://$BASE/api/status | ConvertFrom-Json
$s.light; $s.matter
```

- 回归历史：以前 `CurrentLevel` 用错类型（非 nullable）导致 HA 一直显示 1；启动恢复时 `NOT_FINISHED`
  跳过回调导致影子停在 200（灯自己亮到 79%）。见 `docs/ARCHITECTURE.md` §5.2。
- 通过标准：改 `level=127` → `light.level=127`、`matter.level=127`、`matter.db_level=127`；
  重启后仍一致；在 HA 里操作后网页 `matter.db_*` 跟得上。

### 4.2 诊断模式优先级

```powershell
# 开诊断（两路 60%/20%）
curl.exe -s -X POST -d "on=1&warm=60&cold=20" http://$BASE/api/diagdrive
# 模拟 App/网页普通命令：应被忽略
curl.exe -s -X POST -d "on=1&level=100&mireds=300" http://$BASE/api/light
# 期望 {"applied":0,"reason":"diagnostic mode active",...}，且 /api/status.diag.on=1
# App 关灯：应退出诊断并关灯，目标亮度/色温保持原值
curl.exe -s -X POST -d "on=0" http://$BASE/api/light
```

- 在 HA / Apple 里改开关、亮度或色温（诊断开启时）均会被拒绝，不应把诊断踢掉；`/api/log` 出现
  `light cmd ignored - diagnostic mode active`（10 s 限频）；
- HA 中可通过设备的 `Operating mode`（Mode Select）下拉框看到 `Diagnostic`，并可手动切回 `Normal` 退出诊断；
- 网页 `POST /api/light` 带 `on=0` 或关闭诊断开关可退出诊断；
- 正常（诊断关闭）时，HA 的开关/亮度/色温应正常生效，网页同步。

### 4.3 配对卡与随机窗口

```powershell
curl.exe -s http://$BASE/api/pairing
# 默认：open=0,ours=0,manual=34970112332,qr=MT:Y.K90AFN00KA0648G00
curl.exe -s -X POST -d "action=open&secs=600" http://$BASE/api/pairing
# 期望 {"ok":1,"manual":"<随机>","qr":"MT:...","remaining":600}
curl.exe -s http://$BASE/api/pairing     # open=1,ours=1,remaining≈...
curl.exe -s -X POST -d "action=open" http://$BASE/api/pairing   # {"ok":0,"err":"busy"}
curl.exe -s -X POST -d "action=close" http://$BASE/api/pairing
```

- 用外部二维码工具/OpenCV 解码 `/api/qr?fmt=json` 的矩阵，须与 `payload` 字符串完全一致；
- HA/Apple 打开窗口时，本页应显示"配对窗口开启(由其他生态)"且不给临时码（ours=0）；此时
  `POST action=open` 返回 `busy`；
- 多生态：先加入 HA，再在 HA 里开启"添加另一个生态"或在设备页开随机窗口，用第二个生态扫临时码；
  之后两边都应能控制。设备无 BLE，第二条路径是否被 Apple Home 接受需实测。

### 4.4 配网与 AP 幽灵

- 清掉 Wi-Fi 凭据（恢复出厂或 `prov clear`）→ 设备开 `LightBar-ES-XXXX`（开放热点）；
  手机/电脑应能看到并连接，页面在 `http://192.168.4.1/`；
- 配网成功后约 15 s AP 关闭；`/api/status.ap_active=0`；手机如有旧的同名开放网络记录，先"忽略"再连；
- **不应再出现** `ESP_XXXXXX` 热点；串口启动日志 `wifi:mode : sta (...)` 不带 `+ softAP`；
- `/api/diag`/`/api/log` 里如出现 `foreign AP torn down (STA forced)` 或 `foreign AP start - forcing STA`，
  说明有外部/残留 AP 被清掉（记录来源用于排查）；
- 有凭据但路由器不可达：45 s 后自动拉起配网热点（`supervisor_task`）。

### 4.5 访问名（mDNS / DHCP / 裸名字）

```powershell
ping -4 lightbar-0609.local
curl.exe -s http://lightbar-0609.local/api/status
curl.exe -s -H "Host: lightbar-0609" http://192.168.1.235/api/status   # 看 .host 字段
nslookup lightbar-0609 192.168.1.1                                       # 仅当路由器本地 DNS 支持
```

- `/api/status.host` 会回显本次 HTTP `Host`；页面右上角徽章显示它（不是固件死文字）；
- 设备自己的名字保持不变：`hostname=lightbar-XXXX`、`url=http://lightbar-XXXX.local/`；
- Windows 上首次 `.local` 解析可能 1–3 s（mDNS 组播+重试）；若页面偶发卡住先 `ping` / 看 `host`
  字段；Android 系统无 mDNS，需路由器本地 DNS 或 IP；
- 多台设备：各自 `lightbar-<MAC 后四位>` 不会重名；`LightBar-ES-<MAC 后四位>` 同理。

### 4.6 硬件限制相关（当前板预期行为）

- **串故障**：接一串/断开一串 → `/api/status.strings` 对应位变化、`/api/log` 有
  `string N OPEN/SHORT - disabled by chip until power cycle`、网页黄框；接回后点「重新检测灯串」
  → 返回 `ok:0` 并提示断电；**拔插 USB-C 后**恢复；
- **ALL_LED_FAULT 锁存**：三串全禁用 → `driver=latched`、`fsm=19`(0x13)；关灯/重启都不能清，
  只能断 VBUS；
- **VINOCP/stuck**：高亮度/两路同时阶跃时可能出现 `driver=stuck`、`chips[].stuck=1`、
  `led STUCK` 日志；当前板属已知采样问题，降亮度或断电重启；
- **INVSTRING / OUT4**：`hw.*.invstring=1`、`strings=3`、OUT4 不参与故障，属正常；
- **SHT40**：`/api/status.temp_valid=1`；传感器读不到时不影响回滚，约 5 s 后 `temp_valid=0`、
  状态灯红色闪烁（不受静默模式屏蔽），灯光仍可正常点亮（过温保护降级），读数恢复约 3 s 后自动恢复；
- **状态灯**：正常白常亮；开"状态灯常亮"关闭（quiet）后正常时熄灭，故障/配对/启动等仍亮；
  亮度滑条 0=全灭（包括故障）。

### 4.7 OTA 回滚（可选）

- 故意构造一个启动自检失败/崩溃镜像：新镜像 `PENDING_VERIFY`，`app_main` 若 `boot_ok=false` 会立即回滚；
- 回滚后 `/api/status` 的 `version` 回到旧版，`slot` 切回原槽；
- 观察 `/api/log`：`lb-ota: boot self-test FAILED - rolling back...` 与 boot 记录。

## 5. 串口（COM4 / USB-Serial-JTAG）

- 115200 8N1；不要随意拉 DTR/RTS（会触发复位）；抓取脚本应保持 DTR/RTS 不变。
- 启动日志包含：`LightBar <ver> boot`、reset reason、`wifi:mode : sta (...)`、mDNS/hostname、
  Matter `server ready (fabrics=N)`、`session established` 等；
- CLI `lb>` 命令（`help` 查看）：`st`, `hist`, `clr`, `m1`, `diag`, `regs`, `probe`, `ledclr`, `sn`,
  `ot [degC]`, `ota <url>`, `ver`, `wifi <ssid> <pass>`, `ip`, `prov [ap|clear]`, `webtest`, `out`,
  `set <0|1> <level> [mireds]`, `cur [hex]`, `slope`, `ss`, `dd <0|1> [warm] [cold]`, `factory confirm`,
  `sens`, `rgb <r> <g> <b>`, `sun [day] [hour]`, `time [epoch]`, `auto <0|1>`。
- CLI 的 `set` 会**退出诊断模式**并同步 Matter（与网页/App 普通命令的"诊断中忽略"不同——CLI 是显式
  台架命令）；`dd` 是诊断驱动。

## 6. 常见误报 / 注意事项

- `idf.py` 的 stderr 中出现 `NativeCommandError` 不代表失败，以 `build exit 0` 为准；
- 注释-only 改动后 app descriptor 的 `build` 时间有时不刷新（增量构建缓存/时间戳原因），以
  `version`、新增行为、`slot`、`pending` 和 bin 哈希为准；
- 重新 OTA 相同版本是允许的（用来验证重启/恢复路径）；设备重启期间 30 s 内 `/api/status` 会短暂失败；
- OTA 期间 `/api/status` 的 `ota_busy=1`，写入完成会先回 `OK` 再重启；
- 浏览器缓存：CSS/JS 响应 `no-store`，但页面 HTML/脚本更新后仍建议 Ctrl+F5；
- **不要**在设备上同时跑两个 OTA/诊断写入；不要手改 `managed_components/`；
- 当前 NVS 约 50 KB 空闲，不要把大量数据写进去；持久化关键日志尚未实现（设计见 README 讨论，
  不在本版本代码中）。
