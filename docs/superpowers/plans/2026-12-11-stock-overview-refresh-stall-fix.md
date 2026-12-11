# 股票总览刷新卡死：问题报告与修复方案

日期：2026-12-11
诊断人：DSH 会话（lead）
状态：待开发实现（用户已明确本次不由 DSH 改码）
关联：同族问题已在天气侧修复（commit `8187cfb`，2026-11-27，已验证）

---

## 一、现象（2026-12-11 09:09，PRE_OPEN）

股票总览页（5 只配置股票）：

| 行 | 符号 | 显示 |
|---|---|---|
| 上证指数 | sh000001 | +0.49% 3652.71 0.97%（昨日收盘，正常） |
| 先导机电 | （配置符号，Tencent 正常返回） | +4.28% 31.92 11.27%（正常） |
| 海量数据 | sh603138 | +2.74% 14.62 8.46%（正常） |
| 国盛证券 | sz002670 | `--` `--` `--`（卡死） |
| 人工智能ETF易方达 | sz159819 | `--` `--` `--`（卡死） |

页脚：`5只  WiFi  待开盘`（09:09，A 股 09:30 开盘，PRE_OPEN 状态正确）。

用户观察：画面长时间停留在此，两行 `--` 不自愈。

---

## 二、根因（三处叠加，与 2026-11-27 天气卡死同族）

### 根因 1：总览刷新是一次性的（one-shot），失败行没有重试路径

- `StockApp::tick` 只在 `overviewRefreshPending_` 置位时调用**一次** `requestOverviewRefresh(nowMs)`，随后立即清零
  （src/app/StockApp.cpp:61-64）。
- `overviewRefreshPending_` 只在 `begin()` / `onEnter()` / `selectPage(总览)` 三处置位
  （src/app/StockApp.cpp:11、19、43）。
- 结果：进入总览页后 5 行各获得**恰好一次**刷新机会；任何一行失败（网络抖动/TLS 失败），在停留在总览页期间永远不会再被尝试。

### 根因 2：非交易状态只刷新当前详情股票（第 0 行）

- `StockController::tick` 的非交易分支（PRE_OPEN/LUNCH_BREAK/CLOSED/NON_TRADING_DAY）只对
  `currentIndex_` 按 `marketClock_.recommendedQuoteIntervalMs(status)` 间隔重刷
  （src/app/StockController.cpp:118-125）。
- 间隔：TRADING=配置值(3-5s)、PRE_OPEN/LUNCH=60s、CLOSED/NON_TRADING_DAY=300s、UNKNOWN=15s
  （lib/core/MarketClock.cpp:55-69）。
- 因此停留在总览页时，背景行（含失败的 `--` 行）永远不会再被 enqueue。round-robin
  （`scheduleTradingCycle`，src/app/StockController.cpp:131-142）只在 `isTrading` 时运行，9:30 开盘前不生效。

### 根因 3：离开股票页后，后台完全停止（天气修复未覆盖股票）

- `StockApp::onExit` 调用 `worker_.setPaused(true)`（src/app/StockApp.cpp:24-27）；
  `StockApp::tick` 开头 `if (!initialized_ || !active_) return;`（src/app/StockApp.cpp:58）。
- MarketDataWorker 暂停 + 控制器不 tick → 离开股票页后报价/分时完全停止更新。
- 对照：天气已在 `8187cfb` 改为主循环 `WeatherApp::tickBackground` 后台拉取（2026-11-27 串口验证：股票页前台时天气照常 `error=OK`）。

### 触发因素：qt.gtimg.cn TLS 链路高频失败（设备侧，非符号问题）

设备串口（2026-12-11 09:10-09:14，COM6 115200）：

```text
[61949457][E][WiFiClientSecure.cpp:144] connect(): start_ssl_client: -1
[net] host=qt.gtimg.cn arb=0ms io=5084ms total=5084ms wifi=3 rssi=-66 ip=10.11.151.75 bssid=58:BE:72:01:D6:A4 ch=6 http=0 native=-1 tls=-1 result=NETWORK
[md] id=649 type=QUOTE symbol=000001.SH provider=TX attempt=1/1 ... result=NETWORK
[md] id=650 type=QUOTE symbol=000001.SH provider=TX attempt=1/1 ... result=NETWORK
[md] id=651 type=QUOTE symbol=000001.SH provider=TX attempt=1/1 dur=983ms http=200 ... result=OK
```

- 3 次尝试 2 次失败（约 2/3 失败率），均为 `start_ssl_client: -1`（已知 SNI 干扰/WiFi 链路问题；
  RSSI -66~-67，BSSID 58:BE:72:01:D6:A4 ch=6，与 11-27 的 CD:84 ch=1 不同——设备漫游过 AP）。
- PC 侧对照（同一时刻，明文 HTTP）：**全部 5 个符号 HTTP 200 数据正常**
  （国盛证券 9.89、人工智能ETF易方达 1.389、上证指数 3649.64、海量数据 14.62、沪深300ETF天弘 1.176）——源没问题，符号有效。
- 同族：t.weather.itboy.net 同样 `native=-11` 读超时，但天气经 open-meteo 故障转移自愈
  （`[appdata] type=WEATHER id=82 error=OK`），且在股票页前台照常拉取——证明 8187cfb 模式有效。

### 结论

5 行在进入总览页时各只有一次刷新机会；在 ~2/3 的 TLS 失败率下，2 行的一次性尝试失败后，
盘前/午休/收盘状态无任何重试路径 → 永远停在 `--`。开盘后 round-robin 会把它们填上，
但这属于"碰巧被别的路径救回来"，不是自愈。

---

## 三、修复方案（按天气修复 `8187cfb` 同一模式）

### 改动 1：总览刷新周期化（必须）

目标：失败行按市场状态推荐间隔自动重试。

建议实现（二选一，推荐 A）：

- **A. `StockApp::tick` 周期重发**：`overviewRefreshPending_` 一次性消费改为——
  当 `selectedPage_ == OVERVIEW_PAGE_INDEX` 且距上次总览刷新 ≥
  `marketClock_.recommendedQuoteIntervalMs(marketStatus_)`（盘前/午休 60s、收盘 300s）时重发
  `requestOverviewRefresh`。`requestOverviewRefresh` 内部已有 stale 判断与
  `hasOutstandingAtOrAbove` 去重（src/app/StockController.cpp:325-334），重复调用安全。
- **B. `StockController::tick` 非交易分支扩展**：除 `currentIndex_` 外，对
  `quoteHealth.lastAttempt` 失败（`lastError != NONE` 或 `!hasQuote`）且超过推荐间隔的行重新
  enqueue QUOTE（当前页背景优先级）。

### 改动 2：后台拉取（建议，与天气对齐）

- `StockApp::onExit` 去掉 `worker_.setPaused(true)`；新增 `StockApp::tickBackground(uint32_t nowMs)`
  （`consumeMarketResults` + `controller_.tick(nowMs, device_.localDateTime())` + 周期总览刷新），
  由 src/main.cpp 的 `loop()` 在 `appManager.tick` 之前调用（照 `WeatherApp::tickBackground` 模式，
  src/main.cpp:130-137）。
- 渲染仍由 `active_` 门控（src/app/StockApp.cpp:84），dirty/fullRedraw 行为不变，不会引入周期性全屏闪烁。

### 改动 3：不需要改传输层

根因 1+2 修复后，60s 周期重试即可自愈 qt.gtimg.cn 的间歇性 TLS 失败；故障转移（Tencent → EastMoney）
与 `maybeProbePrimary` 保持现状。

### 测试与契约同步

- 新增/更新 native 测试（pio test -e native，本机无 g++ 需在 CI 跑）：
  - 失败行在推荐间隔后自动重试（非交易状态）；
  - 总览页周期刷新契约（不再一次性）；
  - 离开页面后台仍拉取（若实现改动 2）。
  - 涉及文件：test/test_market_request_policy、test/test_market_controller_qos、test/test_market_retry_deadline、
    新增用例可放 test/test_market_controller_qos。
- 校验器：若 validate_dashboard_apps_contract.py / validate_app_shell_contract.py 断言了
  `setPaused` 或 tick 门控行为需同步更新（本次检查未见此类断言，实现时确认）。

### 必查（AGENTS.md required checks，全部通过后才能烧录/推送）

```bash
python tools/validate_tdisplay_setup.py
python tools/validate_provisioning_contract.py
python tools/validate_http_transport_contract.py
python tools/validate_app_shell_contract.py
python tools/validate_direct_navigation_contract.py
python tools/validate_dashboard_apps_contract.py
python tools/validate_bambu_cloud_contract.py
python tools/validate_bambu_pubsub_timeout_contract.py
python tools/validate_bad_apple_contract.py
pio test -e native
python tools/prepare_bad_apple_asset.py
pio run -e lilygo-t-display-s3
```

### 验收标准

1. 盘前（09:00-09:30）进入总览：人为让 qt.gtimg.cn 失败一轮后，失败行在 ≤60s（一个推荐周期）内自动重试并填上；
2. 离开股票页 ≥10 分钟后返回：总览数据为最新一轮（非进入时一次性快照）；
3. 盘中行为不变：当前页 3-5s、round-robin 背景行照常；分时 60s 不变；
4. 无周期性全屏闪烁（渲染仍由 dirty 门控，partial redraw 不变）；
5. ≥10 min 无 watchdog/panic/自动重启；heap 与 Stock/Weather/Bambu 共存正常；
6. CI（test-and-build + native-windows）双 SUCCESS 后才可按应用区烧写规则部署
   （0x10000 应用镜像，保留 NVS/bootloader/partitions）。

---

## 四、时间线

- 2026-11-27：`8187cfb` 天气后台拉取 + in-flight 退休 + 仲裁器有界等待（已烧录验证，CI 双绿）。
- 2026-12-11 09:09：用户发现股票总览 2 行 `--` 卡死（PRE_OPEN）。
- 2026-12-11 09:10-09:14：串口诊断 + Tencent API 对照（本报告）。
- 待办：开发按本方案实现 → 必查全过 → 烧录验证 → 推送。
