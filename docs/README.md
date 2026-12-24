# LightBar 开发文档

当前固件版本：**0.9.4**（2026-12-24）
本目录面向两类读者：**接手/交叉审查本项目的工程师或 AI**，以及之后回来改固件的作者本人。

> 本仓库只发布源码。内部硬件改版规划（后续板卡的具体选型、引脚、分区安排）**不在公开范围**；
> 本目录只描述**当前硬件（PCB3_3）**的既有限制，以及固件为此做的妥协。

## 阅读顺序

| 文档 | 内容 |
|---|---|
| [HARDWARE_COMPAT.md](HARDWARE_COMPAT.md) | **先读**。当前 PCB3_3 的硬件设计限制，以及固件为什么写成现在这样（EN 硬上拉、无 INT/PG、无 UVLO、INVSTRING、VINOCP、4 MB Flash 等） |
| [ARCHITECTURE.md](ARCHITECTURE.md) | 系统架构：启动顺序、任务/锁、控制链路、安全门禁、Matter 数据模型与同步规则、配网/mDNS、OTA、配对窗口 |
| [CODE_MAP.md](CODE_MAP.md) | 逐文件职责、关键函数、调用关系、修改禁区 |
| [HTTP_API.md](HTTP_API.md) | HTTP 接口、参数、返回字段与语义 |
| [TESTING.md](TESTING.md) | 构建、OTA、真机验证清单，以及怎么用接口读数验证本次改动 |

## 交叉审查重点（给另一个 AI）

1. **不要"修"掉硬件妥协**：当前板上 TPS92390 的 EN 硬接 VDD33、INT/PG 未接、UVLO 悬空、
   OUT4 悬空、输入采样网络不独立。代码里对应的"做不到"分支（重新检测灯串失败、
   ALL_LED_FAULT 只能断电清、VINOCP 只记录不判故障、INVSTRING 被忽略等）**不是 bug**。
   `CONFIG_LB_REV_NEW` 是为后续硬件准备的分支，**当前板必须保持 n**。
2. **Matter 属性同步规则**（历史 bug 高发区）：
   - `CurrentLevel` 是 nullable uint8，写它要用 `esp_matter_nullable_uint8()`；
   - `ColorTemperatureMireds` 是非 nullable uint16，写它要用 `esp_matter_uint16()`；
   - `attribute::update()` 在"值未变化"时返回 `ESP_ERR_NOT_FINISHED` → `update_or_report()` 会当成功
     并且**跳过 POST_UPDATE 回调**，所以不能依赖回调来维护影子值；
   - `lb_matter_sync_target()` 必须**无条件发布**三者，并在成功后把影子（`s_on/s_level/s_mireds`）
     对齐到目标；不要改回"影子不同才发布"的写法，否则会出现"灯自己亮到 79%"或"HA 显示 0.4%"。
3. **诊断模式优先级**：诊断模式开启期间，Matter 的 OnOff/Level/色温写入在 `PRE_UPDATE` 被拒绝
   （`ESP_ERR_INVALID_STATE`），网页 `/api/light` 返回 `applied:0, reason:"diagnostic mode active"`；
   **唯一例外**是明确关灯（OnOff=false / `on=0`），它会退出诊断并保留原目标亮度和色温。
   不要恢复"任何灯光命令都退出诊断"的旧规则。
4. **配网热点不变量**：AP 只允许在 `start_ap()` 拥有 `s_ap_active` 时存在；`stop_ap()` 必须
   不设条件地强制 STA；启动有凭据时在 `wifi_prov_init()` 里提前 `stop_ap()`。不要重新加
   "只有我们开的 AP 才关" 之类的条件，否则 `ESP_XXXXXX` 幽灵热点会回来。
5. **mDNS 只有一个栈**：`CONFIG_USE_MINIMAL_MDNS=n`，Matter 与网页名字都由 IDF mDNS 服务；
   `lightbar-XXXX` 是 delegated hostname（Matter 占用主主机名）；服务注册可能因主主机名
   尚未设置而失败，所以有 500 ms 重试。不要重新启用 minimal mDNS，也不要再起第二个 mDNS 实例。
6. **配对窗口只有一个**：设备端生成的随机码（`/api/pairing`）只负责自己的窗口；若窗口已被
   其他生态打开，必须返回 `busy` 并提示用对方的码。不要尝试读取/缓存别人窗口的码。
7. **安全门禁**：任何灯光输出都必须经 `lightbar_out_apply()`；所有外部命令都只是改目标，
   是否真的输出由 `safety_sm_gate_open()` 决定。启动时必须先 `safety_sm_recorder_boot()`
   把 BRT 清零再写任何寄存器。不要绕过 `lightbar_out` 直接写 TPS92390 亮度/电流寄存器。
8. **HTTP 无鉴权**：`/update`、`/api/*` 均无认证、无 TLS，只应部署在可信局域网。不要在文档
   或注释里暗示它有安全性。
9. **体积账**：4 MB Flash 的 OTA 槽只有 1.875 MB，当前 app 约 1.87 MB（95%）。加蓝牙实测
   会到 2.25 MB 装不下，所以蓝牙已彻底移除、配对只走 IP/on-network。新增功能前先算体积。
10. **公开边界**：内部硬件改版讨论（具体代号、选型、引脚规划、分区规划等）不要写进公开仓库；
    本目录只用"当前板 / 后续硬件版本（`CONFIG_LB_REV_NEW` 分支）"这类中性说法。

## 版本与变更

逐版本变更见仓库根目录 [CHANGELOG.md](../CHANGELOG.md)。
