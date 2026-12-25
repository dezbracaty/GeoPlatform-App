# Journal 协议、执行与证据

下面源码路径相对 `APP_ROOT`。Python 工具随 App 交付，完整宿主和独立 App 使用同一份实现；共享场景在 `APP_ROOT/tests/TestAssets/scenarios`。

## 真实定义与场景

- `tools/journal/journal_runner.py`：`load_journal()`、允许的 entry kinds、回放、比较与 `finish_result()`。
- `tools/journal/journal_execution_session.py`：CLI/GUI 共用的启动、握手、环境、结果目录和清理。
- `tools/journal/run_gui.sh`：从 App 根目录启动网页工作台；回放使用同一个 session。
- `docs/acceptance.md`：应用场景约定、受控模型与独立参考。
- `tests/TestAssets/catalog.json`：初始化入口与场景根；按实际候选资产查找示例，不固定场景清单。

## 先复用场景、资产和执行能力

从现有场景核对真实输入入口、前置配置、对象生命周期、可观察终态与独立预期。复用操作片段时重新确认 objectName、坐标与时序适用于当前界面，不将旧场景中的 opaque DB ID 或当前输出当成新真值。
资产仓库 `APP_ROOT/tests/TestAssets/models/basic/manifest.json` 列出受控模型及用途；按实际资产核对相关几何/路径参考。先检查是否覆盖当前需求，再补确实缺少的最小资产，不为每个操作复制一个模型目录。共享资产变更需检查依赖它的场景和预期。
`journal_runner.py` 已有 `load_journal()`、比较器、`finish_result()`；`JournalExecutionSession` 负责进程/握手/清理，`session_repository.py` 负责会话目录和文件管理。只增加场景时直接使用这些能力，不再实现手工发送/调度、截图比较或报告汇总。
测试资产需要来源、单位和独立预期即可，不添加与现有协议平行的业务查询/断言系统。扩展正式观测能力前先判断现有原生检查或断言是否足够；缺少能力时明确缺口，不能用注入状态或绕过生产入口补出“通过”。

每批普通场景先用候选 App 从空配置根后台严格回放 catalog.json 指定的初始化 Journal（当前入口 `initialization/01-a500-guide/events/Journal.gpjournal`），确认退出、A500 与向导状态落盘。仅复制 `GeoPlatform.ini` 和 `slicing/selection.conf` 至每个场景及每次复测的新配置根；初始化失败阻断队列并保留诊断，不跨批次或平台复用模板。显式空配置场景不复制模板；仅选择此类场景时无需初始化。
已有普通进程／手动回放不自动获得该保护，须先建立并核对场景的起始状态；见 `docs/acceptance.md`。

## 文件结构

```text
<scenario>/
├── events/Journal.gpjournal
├── metadata.json
└── <必要输入资源>
```

运行时 Journal 顶层仅 `entries` 和可选 `mainWindowLogicalSize`（两个正整数），操作结构为 `atMs/kind/payload`。`atMs` 非负且不递减，同一时刻按数组顺序执行。信号标记为 entries 中独立的 `#signal` 字符串。不要写 `formatVersion`、`sequence` 或把 metadata 版本重复进 Journal。
正式验收入口将源检查点的基准标识按 [基准解析规则](../../../../docs/verification-methods.md#共用-journal-的基准解析)
物化为可直接回放的运行时 Journal：平台基准优先，仅缺文件时回退 common，不因不一致回退。原生 `.gpjournal` 打开使用现有运行时格式。
当前 kind 包括 `input.mouse/key/imeCommit/pointer/wheel/dragDrop/close`、`action`、`capture.db`、`verify.db`、`verify.screenshot`；添加内容前以 `ENTRY_KINDS` 和实际 payload 校验为准。
`metadata.json` 保存名称/描述，必要时含 `applicationEnvironment`；它是独立进程的设置，不是 Journal entry。

## 输入与等待

先查真实 QML `objectName` 与窗口，如 `window.objectName="geoplatform.main"`。目标定位下 `position` 是控件局部逻辑坐标；固定窗口场景的绝对逻辑坐标按其布局前提使用，不拿高 DPI 截图的物理像素直接点击。
前台真实录制保留 press/release、keys/buttons 状态及真实业务信号、动画 start/stop，不伪造完成事件。严格回放使用后台环境，不抢占前台。App C++ 统一在首步前同步恢复并核对文件记录的 `geoplatform.main` 逻辑客户区（含自绘 AppBar），默认目标 1440×960，普通启动按工作区适配；记录尺寸不符则失败。Python 或外部脚本不另设窗口尺寸、不按基准图强制 DPR 或做缩放补偿。通用 Session 不决定 DPI；正式 Windows 场景由 `run_acceptance.py` 统一传递子进程环境 `QT_ENABLE_HIGHDPI_SCALING=0`、`QT_SCALE_FACTOR=1`、`QT_FONT_DPI=96`，macOS/Linux 保持原生 DPR，不另造 profile 或修改桌面设置。
由 C++ 脚本执行器按时间、真实非动画信号名称及次数严格匹配，并按当前组的动画 stop 标记等待已观察到且仍在运行的对应动画结束；Python 共享工具负责会话、原生进度与正式 DB/截图比较，不另建输入调度或业务实现。`wait`、`assert` 或 execute-QML 等 kind 不属于现有协议，业务仍 pending 时不提前读取终态。
`file.import` 的相对输入路径由 runner 以 Journal 所在目录解析，截图 action 的相对路径有结果输出语义；依当前实现确认，不从调用 shell 的 cwd 猜路径。

## 执行会话

`journal_runner.py --run ... --app ... --output ...` 使用共享 JournalExecutionSession。必需参数 `--app` 指定独立实例的可执行文件，session 选择本地端口，以 replay ID 验证身份和 ready；不要向碰巧监听的另一个程序发送命令。
`--output` 必须是新目录。保留输入哈希、entry 结果、startup log、`execution_result.json` 与 `verification_report.html`。结果路径通过正式服务与 session 获取，不硬编码开发者日志目录。
包含 `applicationEnvironment` 的场景需要由 session 启动程序；测试 fixture 环境需与实际设备任务区分。关闭/清理失败也纳入执行结果，不能丢弃诊断后重写为成功。
`APP_ROOT/tools/run_acceptance.py` 在正式 session 之后执行 metadata 声明的业务检查并保存 `case_result.json`。Windows 和 macOS 本地全量回归从 `cmake --workflow --preset regression` 发起，工作台后台复用同一执行器。批次主题写入每次尝试的 App INI。应用退出并收集证据后清理临时目录。GUI 直接回放仍只报告 Journal 原始 acceptance。

## 断言与结果

运行时 `verify.db` 比较声明格式的独立 `expectedSerialized`，格式为 `transdb.cereal-portable-binary.v1`。`capture.db` 只收集数据。正式截图步骤在运行时通过 `payload.baseline` 绑定有效的独立标准。`verify.screenshot` 与 `screenshot.capture` 统一在后台进行按原尺寸逐像素比较完整原始窗口 RGBA（包括 FPS，无排除）。截图指定 `geoplatform.main` 完整窗口，不回退其他窗口；原始 PNG 按实际 DPR 保存，要求尺寸一致，不缩放、不模糊、不做 OCR；报告复用正式 Python 后台纯像素比较及 diff，不重复比较。缺标准或不一致不能自动替换标准。
`finish_result()` 要求非空且完整执行、无执行/清理错误、原生状态非 failed/cancelled、无 not_run 或非 reviewRequired 的 failed 步骤才给 execution success；标记 reviewRequired 的 failed 比较仍允许执行成功。有效比较全通过，或 validate 模式下原生通过、无比较且所有步骤通过（不含 capture.db）的 replay-only，均可给 acceptance=passed（无禁用比较或待复查项）。后台比较未完成为 pending，有效比较差异或额外尾信号为 needs_review，仅采集 DB 或禁用比较为 not_verified。
`journal_runner.py` CLI 返回码：passed 或 needs_review 为 0，执行失败为 1，其余执行成功但未完成验证为 2。保留 acceptance 与 success 的区别；严格业务回归须核对所有声明的正式比较与最终场景 `case_result.json` 的 status=passed；缺标准不能通过，不凭 replay-only 或退出码 0 放行。
用户要求几何/文件/业务状态验收时，结果需要相应证据。独立检查可以与 Journal 配合，但应单独说明结论范围，不能修改正式报告伪装已有内置断言。
现有历史场景可能只有操作与截图，先评估覆盖，不因在场景目录中就视作已通过用例。
