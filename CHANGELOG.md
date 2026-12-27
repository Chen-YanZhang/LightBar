# 更新日志

本文件记录每一版固件的对外可见变更。版本号取自 `firmware/version.txt`，
设备运行时也可通过 `GET /api/status` 的 `version` 字段读取。

## 0.9.12 — 2026-12-27

**网页预设支持再次点击取消**

- 网页预设卡片支持再次点击取消（`POST /api/preset id=none`，兼容 `off`/`cancel`）：关闭日光跟随并将预设状态置为手动（`255`），保持当前开关/亮度/色温不变且不向 Matter 写入色温（不打断 Apple Home 自适应照明）。

## 0.9.11 — 2026-12-27

**修复 Apple Home 与网页色温双向同步**

- `lb_matter_sync_target()` 合并投递至 CHIP 事件循环，并改走 `ColorControlServer::moveToColorTempCommand()`（`kExecuteIfOff`、`transitionTime = 0`），自触发回调中合并上报 `ColorMode`、`EnhancedColorMode`、`RemainingTime`，解决网页调色温时 Apple Home 详情页光条颜色不实时刷新的问题。
- Matter 色温回调在非内部同步且非诊断模式下自动清除网页激活预设（`safety_sm_set_active_preset(255)`）。
- 初始化显式设置 `couple_color_temp_to_level_min_mireds = LB_CT_COLD_MIREDS`（修复默认值 `1 < 200`）；`safety_sm.h` 补充 `extern "C"` 保护。
- `GET /api/status` 的 `matter` 对象新增 `cm`/`ecm` 诊断字段（`ColorMode`/`EnhancedColorMode`）。

## 0.9.10 — 2026-12-26

**修复色温气泡遮挡并加入滑条过渡动画**

- 调整 `.lum-bar` / `.cct-row` / `.cct-knob` / `.cct-tip` 层级，修复拖动色温滑条时气泡被亮度条遮挡的问题。
- 点击亮度条或色温滑条不同位置切换时加入 60 fps 临界阻尼弹簧过渡动画，拖拽时保持 1:1 实时跟随。

## 0.9.9 — 2026-12-26

**精简网页概览文案**

- 移除网页概览页多余注释类文字（如自动色温太阳高度角提示等），对齐 v4.2 极简视觉设计。

## 0.9.8 — 2026-12-26

**网页控制台 v4.2 改版、预设亮度记忆与 AMOLED 2.0 设计规格**

- 网页控制台升级为 v4.2（浅色陶瓷 / 深色 OLED、吸顶毛玻璃 5 页签顶栏、跟随式亮度读数与随亮度/色温变化的双层光晕）。
- 新增 NVS 持久化预设亮度记忆（`mem_sun`/`mem_read`/`mem_focus`/`mem_night`、`cur_pre`）及 `POST /api/preset` 接口；`GET /api/status` 新增 `presets{active,mem[4]}`。
- 新增二代硬件 3.19" AMOLED 屏（262×928）UI 与功能设计规格 `docs/AMOLED_UI_SPEC.md`（仅设计文档，暂未编写屏幕固件）。

## 0.9.7 — 2026-12-26

**顶栏滚动吸顶与任务栈折叠展示**

- 顶栏在桌面与移动端页面滚动时固定锁定在顶部。
- 高级页任务栈改为可折叠下拉栏：折叠状态显示余量百分比，展开显示总量、余量与历史最低余量（HWM）。

## 0.9.6 — 2026-12-26

**合并安全与稳定性复查修复、板温缺失告警与 Matter 诊断模式指示**

- 合并固件复查修复：安全门禁在总线锁内二次复核并在关闭期间持续写 `DISPLAY_BRT=0`；任务看门狗超时改为重启；严重故障最多自动重试 5 次后进入 `FAULT_LOCKOUT`；I²C 错误码消歧；跨站 POST `Origin` 校验；Matter/HTTP 启动失败回滚等。
- 无板温传感器或连续读失败时保持允许输出（过温保护降级），状态灯红色闪烁告警（`LB_ST_NO_TEMP`，不受静默模式屏蔽），并在网页说明中同步含义。
- 新增 Matter `ModeSelect (0x0050)`（`Normal` / `Diagnostic`）向 HAOS 展示诊断模式状态，并新增任务栈高水位线（HWM）遥测。

## 0.9.4 — 2026-12-24

**诊断模式优先级修正；补齐文档与源码注释**

- 诊断模式开启后，来自 Home Assistant / Apple 家庭 / 网页概览的亮度、色温、开灯命令会被忽略
  （不再导致诊断模式被"自适应灯光"回写瞬间踢掉）；在 App 里**关灯**仍是安全出口：退出诊断并关灯，
  且保留原本的目标亮度/色温。网页与 App 两条路径行为一致。
- 网页诊断模式说明同步更新：诊断期间普通灯光命令不生效，关闭诊断开关即恢复。
- `GET /api/diag` 增加 `nvs` 使用统计（used/free/total/ns），便于评估日志/持久化容量。
- 补齐 `docs/` 项目文档（架构、硬件限制与代码妥协、代码地图、HTTP API、验证手册），
  并为固件全部 `.c/.cpp/.h` 与网页源码补充文件头注释（无功能变更）。

## 0.9.3 — 2026-12-24

**诊断模式不再被 App 灯光命令关闭**

- 诊断模式开启时，Matter 对 OnOff / CurrentLevel / ColorTemperature 的写入在属性更新前被拒绝
  （`ESP_ERR_INVALID_STATE`），`/api/light` 返回 `applied:0, reason:"diagnostic mode active"`；
  只有明确关灯（OnOff=false / `on=0`）会退出诊断。
- 网页诊断模式提示更新。

## 0.9.2 — 2026-12-24

**修复"重启后灯自己亮到 79%" / HA 亮度偏差**

- `lb_matter_sync_target()` 改为无条件发布 OnOff / CurrentLevel / ColorTemperature：
  Matter 的 NONVOLATILE 属性在开机时会从它自己的 NVS 恢复，可能与本机目标不同；无条件发布保证
  开机后数据模型、影子与物理目标一致。
- 验证：开机后 `light` / `matter`（影子）/ `matter.db_*`（数据模型）三组读数一致。

## 0.9.1 — 2026-12-24

**修复属性影子与实际发布脱节**

- `lb_matter_sync_target()` 在发布成功后把影子（`s_on/s_level/s_mireds`）对齐到目标：
  当写入值未变化时 esp_matter 会跳过属性回调，旧影子会一直保留，导致下一次控制器写入按旧值
  重新点灯（灯从 level 1 "自己"跳到 200）。

## 0.9.0 — 2026-12-13

**Matter 配对卡片改版、随机临时配对码与设备端二维码**

- 配网页「添加到 Home Assistant」改为通用「Matter 配对码」：左侧手动码 + 右侧二维码；
  说明改为任意 Matter 生态即可添加。
- 新增 `POST /api/pairing`：设备本地生成随机 27-bit passcode、12-bit discriminator、16 字节 salt，
  PBKDF2 → SPAKE2+ verifier → Enhanced Commissioning Window（默认 10 分钟）；`GET /api/pairing`
  返回 `open/ours/remaining/manual/qr`；若窗口已被其他生态打开，返回 `busy` 并提示使用对方显示的码。
- 新增设备端二维码渲染（`GET /api/qr`，SVG；`?fmt=json` 返回矩阵用于测试）；二维码编码器经
  OpenCV 解码验证（RS 生成多项式与格式位排布修正）。
- 尝试启用 BLE 以支持 Apple 家庭配网，但固件体积约 2.25 MB，超过 1.875 MB OTA 槽，已回退；
  配对仅使用 IP/on-network（QR/手动码的 rendezvous 声明为 IP）。
- 修复从 HTTP 任务直接调 CHIP 栈导致的 panic（配对窗口操作加 CHIP 栈锁）。

## 0.8.14 — 2026-12-13

- 新增 `GET /api/qr`（设备端生成 Matter 配对二维码 SVG）与 `qr_svg.c` 编码器；
  为 0.9.0 的配对卡片做基础。

## 0.8.13 — 2026-12-13

- 修复深色模式下开关选中态仍显示灰色的问题：深色灰色轨道规则限定为 `input:not(:checked)`，
  选中时保持 iOS 绿色。

## 0.8.12 — 2026-12-13

- 修正色温属性（ColorTemperatureMireds）的写入类型为非 nullable `uint16`；此前用错类型导致
  色温发布失败（网页/HA 色温不同步）。

## 0.8.11 — 2026-12-13

- 修复 CurrentLevel 发布：改为 nullable uint8 构造；所有属性发布检查返回值并打印告警，
  不再静默失败。为 Matter 属性影子/数据模型增加只读诊断字段。

## 0.8.10 — 2026-12-13

- `/api/status` 的 `matter` 增加 `db_on/db_level/db_mireds`（直接从 Matter 数据模型读取），
  用于区分"影子过期"与"发布失败"。

## 0.8.9 — 2026-12-13

- Matter 端点创建时从当前目标播种影子；`kServerReady` 后再强制同步一次，避免开机后
  HA 显示旧默认值（200/79%）。

## 0.8.8 — 2026-12-13

- 网页所有开关改为 iOS 风格：开启=绿色（浅色 `#34c759` / 深色 `#30d158`），关闭=灰色。
- `/api/status` 新增 `matter` 影子读数（on/level/mireds），便于排查网页/App 不同步。

## 0.8.7 — 2026-12-13

- 页面右上角状态徽章改为显示本次请求的 HTTP `Host`（实际用哪个名字访问），不再固定显示
  `.local` 名字；概览页字段改为「mDNS 名字」。

## 0.8.6 — 2026-12-13

- 加固名字访问：mDNS 任务优先级 1→5、lwIP socket 池 10→16、HTTP 最大连接 7→6；
  IP 变化时先发 goodbye（TTL 0）再重新发布记录，客户端缓存立即失效。
- 说明：Windows 对 `.local` 的首次解析仍可能需 1–3 s（客户端行为，设备无法改变）。

## 0.8.5 — 2026-12-12

**按名字访问设备，不再依赖会变化的 IP**

- 设备在局域网内以 `http://lightbar-XXXX.local/` 自我命名，`XXXX` 取自芯片出厂
  eFuse MAC 的后两字节，与配网热点 SSID `LightBar-ES-XXXX` 完全一致。同一份固件
  刷到任意板子都会自动生成各自的名字，无需逐台配置，同一网络下多台设备不会重名。
- 与 Matter 共用同一个 mDNS 服务（`CONFIG_USE_MINIMAL_MDNS=n`，UDP 5353 只能有一个
  监听者）：Matter 占用主主机名，本机名通过 delegated hostname 并存；同时广播
  `_http._tcp`（TXT: `model` / `version`），便于服务发现工具列出设备。
- 同一个名字同时作为 DHCP 主机名上报，支持本地 DNS 的路由器可直接用
  `lightbar-XXXX` 解析（Android 系统不带 mDNS 解析器，这条路径是必要的后备）。
- 网页：概览页新增「局域网地址」；配网页在配网前后都会写出设备将来的访问地址。

## 0.8.4 — 2026-11-20

**配网热点恢复为开放网络**

- 撤销 0.8.0 的 WPA2 方案：全新设备在配网之前无法得知「密码 = 芯片 MAC」，
  只能通过串口读取，实际使用中形成先有鸡还是先有蛋的困境。
- `LightBar-ES-XXXX` 重新作为开放热点，仅在配网窗口期存在，配网成功后随即关闭。
- 移除 `/api/prov` 的 `ap_pass` 字段及网页上的相关提示。

## 0.8.3 — 2026-11-20

**配对码与广播身份更准确**

- QR 配对码中的发现能力由「BLE」改为「IP 网络（on-network）」：本固件未编译蓝牙，
  配网实际走局域网 mDNS，原声明会让配网器先做一轮注定失败的蓝牙扫描。
  手动配对码不变（Matter 短码格式本身不含该字段）。
- 开启 commissionable mDNS 的身份字段：`nn` 节点名、`dt` 设备类型 `268`
  （`0x010C` Color Temperature Light，与端点描述符严格一致）。

## 0.8.2 — 2026-11-14

**白天 / 黑夜显示主题**

- 网页右上角新增 ☀/🌙 开关：点按切换明暗并记忆在浏览器本地；双击恢复跟随系统。
- 深色样式由 `prefers-color-scheme` 媒体查询改为 `html[data-theme]` 属性驱动，
  `<head>` 内联脚本在样式表加载前确定主题，刷新不闪烁；`color-scheme` 同步更新，
  滚动条等原生控件配色跟随。

## 0.8.1 — 2026-11-14

**状态灯「常亮」开关**

- 说明页新增「状态灯常亮」开关：关闭后正常运行（原本白色常亮）时状态灯熄灭，
  只有事件才点亮——配对窗口、启动中、故障、超温、驱动无应答、灯串被禁用都照常显示，
  事件消失后自动回到熄灭。设置持久化，切换立即重绘。
- `/api/led` 支持 `quiet=0|1`，`/api/status` 新增 `led_quiet`。

## 0.8.0 — 2026-11-13

**修复幽灵热点；品牌名统一为 LightBar**

- 修复历史遗留的 `ESP_XXXXXX` 幽灵热点：旧版固件在关闭配网热点时只清空 SSID 配置，
  驱动会把空配置以出厂默认名重新广播，且该状态被驱动自身持久化。现在改为强制回到
  纯 STA 模式，并对任何非本固件拉起的 AP 逐出（含开机抢占与事件守卫）。
- 配网热点改为 WPA2-PSK、密码取芯片 MAC（该方案已在 0.8.4 中撤销，见上）。
- 统一设备显示名为 `LightBar`。

---

更早的 0.7.x 版本主要围绕驱动点灯、亮度/色温控制与安全状态机展开，未逐条记录。
