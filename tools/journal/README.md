# Journal 场景测试与录制

本目录是随 App 维护的 Journal 工具实现。正式回归通过 CTest 发起。
下述命令从 App 仓库根目录执行，完整宿主可以先进入 `App/`。
SDK 提供应用端 C++ Journal 服务。从 App 根目录运行 `cmake -DTEST_ASSETS_REF=main -P cmake/thirdparty/fetch_test_assets.cmake`，将共享场景和模型准备到 `tests/TestAssets`。需要固定候选时，把 `main` 换成完整提交 SHA。省略 `TEST_ASSETS_REF` 时，脚本仅检查已有检出。工作台默认使用该目录，也可通过 `--assets` 指定已准备的检出。

Journal 的交互入口是网页工作台。电脑 A 运行 Python 服务和 GeoPlatform，电脑 B 使用浏览器访问；录制、回放、比较、输入与结果文件均保留在 A。浏览器刷新或断开不会停止任务。

## 启动工作台

```bash
python3 -m pip install -r tools/requirements.txt
bash tools/journal/run_gui.sh --application /path/to/GeoPlatform
```

启动后显示本机地址并打开浏览器。Python 无需 Tk。局域网访问时指定受信任网络中的本机 IPv4 地址：

```bash
bash tools/journal/run_gui.sh --application /path/to/GeoPlatform --listen 192.168.1.10
```

B 直接打开 A 的局域网地址即可进入工作台。`--port` 设置工作台的 HTTP 端口（默认 8765），与应用的 Journal RPC 端口（默认 9999）独立。具备该地址访问权限的设备可以查看证据并控制本机回放，请只在本机或受信任的局域网内提供服务。旧脚本的 `--token` 参数和 `/api/login` 请求仍可使用，参数值已无实际作用。

工作台提供“场景库”“回放记录”“录制”。设置中的程序与导出目录均为 A 上的路径。场景默认来源为服务启动指定的 App `tests/TestAssets`；需要使用独立平台资产时，通过 `--assets <目录>` 显式指定，实际目录显示在服务状态并写入正式报告的 `assetsRoot`。网页不编辑标准。勾选决定本次批次，搜索只筛选显示，启动后队列固定。

导出目录默认无需配置：工作台使用执行电脑 A 的 Python `tempfile` 系统临时目录（macOS 通常为 `$TMPDIR`，Windows 为 `%TEMP%`，Linux 通常为 `/tmp`），为每次需要导出的回放创建独立的 `geoplatform-journal-exports-*` 目录，具体路径记录在本次任务日志中。批次内的同名文件继续由正式执行器按场景隔离。可用 `--exports` 或网页设置显式指定 A 上已有的目录；清空设置即恢复默认临时目录。正式报告照常归档声明产物；原始临时导出文件保留供诊断，也可能被系统临时文件清理机制清除。

服务通过 `tools/run_acceptance.py` 复用独立实例启动、业务验收、后台整图比较和进程清理。每个批次先用候选程序回放一次初始化 Journal，核对落盘配置并确认应用退出，然后为每个场景和每次复测复制独立配置根。主题写入本次副本，应用退出并收集证据后清理该副本。初始化失败时结果保留诊断和未运行清单，队列不会启动。

Server 通过 `--parallelism` 设置默认并行数，默认 3。网页可在批次启动前指定正整数。各实例共用资产，各自持有连接、进程及结果目录。有空位即补充下一场景。暂停停止补位并等待当前实例结束，取消通知当前各实例并阻止后续任务。逐项暂停使用串行，在应用清理后的场景边界生效，暂停时后台比较继续。

单个场景失败后记录结果并继续下一项。清理失败记到对应场景，并保留涉及的暂存数据。首轮结算后，对符合条件的失败场景最多串行复测两轮。准备阻塞、pending、取消和清理失败的场景跳过复测。共享程序或部署依赖变化时停止复测。首轮保留原场景目录，两轮复测分别写入 `serial-recheck/<场景>` 和 `serial-recheck-2/<场景>`。`attempts` 保留各轮结果路径，串行通过另标“复测通过”。录制、待重试保存、回放和配置修改互斥。

回放记录统一展示截图、完整原始 DB 字节比较和产物证据；图片支持并排、本次、原始差异及原尺寸同步缩放拖动。自动结论直接读取正式报告，人工备注单独保存为 `review-decisions.json`，不能改写自动通过或失败。历史记录按当前程序路径与资产目录筛选。场景库的最近回归结果按实际程序及场景输入哈希匹配全量批次。手工选择部分场景或点击“重跑失败项”会生成独立的排查批次，原批次仍显示原结论。正式批次按每个场景的最新已完成尝试计数，各轮证据均可查看。

回放记录页的“打开已有结果”接受 A 上的结果目录，读取原始报告且不移动或重写它。
已有结果位于默认回放目录或 `--output-root`。CLI 的显式输出通过 `latest-result.json` 登记后同样可以查看。单次回放使用 `execution_result.json`，批次使用 `summary.json` 与 `screenshot_review.json`，不生成替代判定。

关闭网页不影响 A 的任务。停止服务前先停止并保存录制；终端 Ctrl+C 会请求取消回放并等待清理，未保存录制会阻止正常关闭。此能力不包含服务崩溃或机器断电后的录制内存恢复。

`run_gui.sh` 可用 `GEOPLATFORM_JOURNAL_PYTHON` 选择 Python。旧 Tk 工作台与独立 Tk 对比窗口已退役。

Windows 和 macOS 本地全量回归使用 `cmake --workflow --preset regression`。Windows 在 `build-regression/` 构建并测试，macOS 调度到本机架构的 `build-<arch>-Release/`。CMake 启动本机 Journal Server 并自动派发全部场景，终端显示访问地址。回放结束后关闭本次 Server 并汇总结果，报告写入 `output/regression/`。CLI 定点排障和工作台回放共用 `tools/run_acceptance.py`。
同一入口的原生检查从本轮 App 部署目录和 CMake 选定的 Qt 目录解析 Windows 运行库。
批量验收的单例回放上限为录制时长加 120 秒。到时取消当前用例，记录仍在等待的事件组，并继续其它用例。
共用源 Journal 正在迁移。完成迁移的场景在回放前由该入口解析检查点的基准标识，
生成现有格式的运行时 Journal，并记录源 Journal 与实际选中基准的路径和 SHA-256。
参见 [场景与基准契约](../../docs/acceptance.md#输入与场景契约)。

用正式 CLI 按场景 ID 定点回放。

```bash
python3 tools/run_acceptance.py \
  --application /path/to/GeoPlatform.app/Contents/MacOS/GeoPlatform \
  --cases gcode_layer_slider \
  --output /tmp/gcode-acceptance-result
```

翻录时，`tools/journal/journal_rerecord.py --run <源.gpjournal> --app <可执行文件> --output <新目录>` 启动独立 App 实例，去掉源文档的 `#` 标记，保留完整操作及原 `atMs`，按原顺序执行一遍。App 在同一遍回放中采集真实信号，输出 `events/Journal.gpjournal` 和 `capture/` 下的排程、实际派发时间及运行日志。对于 TestAssets 场景，另传 `--assets <TestAssets根目录>` 以应用主题和输入输出绑定。检查点声明随候选保留，截图、DB 和严格信号验收由正式回归执行。

翻录默认使用正式回归的后台环境：在 macOS 仅核对独立实例身份，不激活它；需要原来的前台行为时显式传 `--foreground`。定点回放生成的 Journal 时，可用 `tools/journal/journal_runner.py --run <Journal> --app <可执行文件> --output <新目录> --background` 复用同一后台环境及独立配置。此选项不改变严格信号或验收规则。

诊断录制文件或已有的运行时 Journal 时，可直接调用同一回放 Session。

```bash
python3 tools/journal/journal_runner.py \
  --app /path/to/GeoPlatform.app/Contents/MacOS/GeoPlatform \
  --run /path/to/recording/events/Journal.gpjournal \
  --output /tmp/gcode-journal-result
```

输出目录必须不存在。`--app` 必填；CLI 只启动独立回放实例。可用 `--port` 指定该实例使用的本机监听端口，默认自动选择。
录制导出的 `.gpjournal` 是应用原生打开的回放文件，使用现有运行时格式。场景资产的共用源 Journal
须经正式验收入口物化，平台基准解析属于该入口的资产加载过程。
macOS 的 `.app/Contents/MacOS/` 子程序启动后，中间层等待 LaunchServices 注册，核对本会话
子 PID、bundle 和可执行路径，从同 bundle 的注册实例中精确识别本会话 PID。正式回归仅核对身份，
不调用 `setfront`；手动启动回放保留原有激活行为，只激活已验证的子 PID。它不会用 `open -a` 启动替代实例；
身份不符、子进程退出或注册超时按普通启动失败保存诊断。
实例须通过 Ready 和 replayId 握手，避免将回放命令发给其他进程。
省略 `--output` 时，从应用的 `journal.paths` 读取 `playbacks`，保存到该目录下的
`session_<时间>_<唯一标识>/`，不依赖运行脚本时的工作目录，也不写入源码目录。
`journal.paths` 的目录规则：录制使用系统应用数据目录；回放不分 Debug/Release，统一使用
可执行文件同级的 `Journal/playbacks/`（`QCoreApplication::applicationDirPath()`），不是 Python 的工作目录。
例如 macOS arm64 独立 App 的 Release 回放位于 `build-arm64-Release/GeoPlatform.app/Contents/MacOS/Journal/playbacks/`。
显式 `--output` 可覆盖本次结果目录；默认目录不可写时明确失败，不静默切换到系统数据目录。
`application.log`、`execution_result.json`、
`verification_report.html`、`reports/` 和 `screenshots/` 均位于同一个会话目录。
回放目录保存执行结果和本次证据。`execution_result.json` 中的 `journalPath`、`journalSha256` 标识
实际传给 Session 的回放文件，直接诊断回放时即为输入脚本。共用场景的正式验收报告另记录源声明与选中的标准。
截图验证按运行时文件的引用读取基准并冻结为本次 expected 副本，与该副本比较，原始证据随结果保留。
结果 JSON 的内部路径（reportPath、applicationLogPath、results[].evidence 等）相对该 JSON 所在目录，
outputPath/sessionPath 写为 `.`；读取时用结果文件所在目录解析，不依赖当前工作目录。
HTML 的内部证据链接也使用相对路径，并进行 URL 编码；整个会话重命名、移动或复制时无需修改文件内容。
外部源脚本、基线和保留实例的临时实时日志仍保留外部路径，报告将外部证据标记为 external；
这些外部资源不随结果目录迁移。运行期返回给 GUI/CLI 的绝对路径不变，仅持久化内部引用使用相对路径。
网页将场景结果保留在回放记录内；CLI 显式 `--output` 可指定本次结果的位置。
应用启动输出先临时保存，连接后才取得正式目录；若启动失败、尚无法取得目录，
诊断保存在系统临时目录 `journal-startup-failed-*`，并输出实际路径（系统可能清理临时文件）。
`application.log` 是截至测试结束的日志；使用 `--keep-app` 时，后续输出仍写临时日志，
`execution_result.json` 的 `applicationLiveLogPath` 和界面日志会标明位置。
自动启动时省略端口则选择空闲端口，不扫描或结束其他进程。
返回码：验证通过 0，执行或验证失败 1，仅执行/取数无验证 2。
应用日志的 error 行另行提示；JSON 检查通过不代表未覆盖的导入/渲染能力也通过。

### 录制与回放的窗口尺寸

普通录制在 `.gpjournal` 文件内保存开始时 `geoplatform.main` 的实际 Qt 逻辑客户区尺寸（含自绘 AppBar）。
录制期间窗口尺寸或状态改变时，不保存成可按固定尺寸严格回放的脚本。
CLI、工作台和桌面打开文件使用同一 C++ 脚本执行器：App 在首步前同步恢复并核对文件记录的客户区尺寸。
文件未记录尺寸时使用 App 的默认设置（目标 1440×960，普通启动按工作区适配）。
文件明确记录的尺寸无法容纳或应用时，回放失败，不缩小后继续。
运行设置中的「回放使用新配置」默认开启。每次直接回放录制时为独立进程创建新的配置根和临时目录，
确认应用退出后清理，报告和截图继续保存到回放目录。关闭时继承工作台运行环境。
正式全量回归和工作台所选正式场景始终使用独立的新配置。
独立测试进程默认清理 Qt 缩放覆盖。

调用方若有明确的测试环境要求，可向 `JournalExecutionSession.run()` 显式传入
`environment_overrides` 字符串字典。该参数在默认清理后应用，仅传给新启动的
测试子进程，并记录到 execution result；不修改调用进程或桌面环境。
未传参数时保留原有行为。通用执行器不决定平台的 DPR 策略，Windows 场景测试的
具体变量由 App `tools/run_acceptance.py` 维护，网页场景测试复用同一入口。

macOS 正式场景批次将渲染设置保存在本次配置根的 `render.ini`。用独立回放验证持久化时，
可在 `environment_overrides` 中对连续几次启动显式指定同一个临时 `GEOPLATFORM_CONFIG_ROOT`。

录制检查点保存系统原生 DPR 的原始 PNG，例如主窗实际为 1440×960 逻辑像素且 DPR 为 2 时，整窗图为 **2880×1920** 像素。
旧场景 metadata 中的 DPR/imageSize 仍作为基线说明，正式场景的逻辑窗口尺寸须符合公共约定。

正式 `verify.screenshot` 严格比较原尺寸整图；尺寸不同即失败，不做缩放、遮罩或容差补偿。
历史辅助报告也保留各自原图尺寸，仅当图片尺寸相同时生成差异提示；网页优先展示原始图与严格差异。
原始 expected/actual 和正式 diff 均保留。详情见 App 的 `docs/verification-methods.md`。

启动工作台服务：

```bash
bash tools/journal/run_gui.sh --application /path/to/GeoPlatform
```

截图验证依赖 Pillow：

```bash
python3 -m pip install Pillow
```

录制页的“开始录制”启动独立应用。连接确认 PID 后开始采集鼠标和键盘，应用启动期间已上报的事件排在第一条操作之前。录制文件保存在工作台的录制目录中。
录制默认保留原有鼠标移动规则，支持悬停和拖动；可填写录制名称。
建议从选择机型、导入模型等初始步骤开始录制；独立回放不会继承当前应用未保存的工程或机型状态。截图候选中的录制提示也可能与回放不同，需审核，不能自动纳入正式标准。
截图与 DB 检查点按需在弹窗中采集，均为候选数据，需人工核对后再纳入正式标准资产。

停止并保存后，可选择录制进行完整诊断回放。回放通过共享 Session 启动独立实例。诊断报告与 App 正式场景验收分开显示。
网页不提供单步、手动 Action、关闭验证、保留测试实例或目录重命名/删除入口；
底层协议和 CLI 原有能力仍由各自入口维护。

录制期间连接中断不会停止 App 录制。保持 A 上的工作台服务运行，重新连接同一录制实例后可继续；
客户端通过现有录制标识确认会话，不会覆盖另一场录制。
停止后若写盘失败，按钮变为“重试保存”。事件、检查点、路径和元数据保留在 Python 内存中，
断线也能重试，不会再次请求 App 停止。保存成功前不能开始新录制；关闭时提示未保存内容。
此能力不包含服务崩溃或进程退出后的持久化恢复。

CLI 和工作台回放均启动独立实例。桌面可直接打开 `.gpjournal`。

## Journal 文档

普通录制或场景使用以下结构：

```json
{
  "entries": [
    {
      "atMs": 0,
      "kind": "action",
      "payload": {"code": "ui.ai.close", "params": {}}
    }
  ]
}
```

旧 `m_events` Journal 和旧文本命令不再支持，也不会自动转换。

文件顶层有 `entries` 和可选的 `mainWindowLogicalSize`。操作对象有 `atMs`、`kind`、`payload`。
名称和描述只写场景/录制目录的 `metadata.json`，不在 Journal 内重复保存。
`atMs` 必须非递减；同一毫秒按数组顺序执行，文件不再包含 `sequence`。
录制在保存时按应用顺序号合并事件与检查点并移除顺序号。事件标记是直接放在数组中的 JSON 字符串，例如 `"#geoplatform.startup.closed"`。标记不含时间，`atMs` 保留操作的原始时刻。
C++ 把首操作前、各操作之间与末操作后的标记分组。业务、窗口等非动画事件继续按名称和次数严格匹配。同名事件按到达顺序消费，剩余事件可以留给后面的组。

录制保留实际收到的 `.animation.start` 和 `.animation.stop`。严格回放允许动画次数变化。当前组里的 `.animation.stop` 标记指定要等待的动画。若回放已观察到对应动画开始且仍在运行，等实际运行次数归零后再继续。同名动画同时运行多次时，要等这些动画全部结束。当前组无对应停止标记，或回放未观察到对应动画在运行时，该动画不阻塞这一步。

严格自动回放逐步骤选择一种等待方式。组内存在非动画事件或 `.animation.stop` 标记时，所需事件到齐且相关实际运行的动画结束后立即派发；只有 `.animation.start` 标记或空组时，按原始 `atMs` 间隔派发。后续时间间隔从实际派发时刻计算。手动、教程及翻录沿用各自原有调度方式；普通诊断回放遵循相同的自动回放等待规则，录制和翻录保留原始 `atMs`。每步的 `dispatchElapsedMs` 记录实际派发时间。`journal.script.status` 的 `waitingSignalGroup` 用 `missing` 列出缺少的非动画事件，用 `waitingAnimations` 列出仍在等待的动画及其当前运行次数。取消回放时，报告保留当时的等待组。

`#render.frame.presented` 是按需的呈现边界标记，同一组最多一次。其他必需事件与动画停止依赖满足后，Journal 请求当前活动文档视图的一帧；只有同步批次开始时间晚于请求、且该帧已经进入 Qt 场景图实际呈现时才上报匹配事件。VTK 延期的 DB 更新必须处理完毕，Filament 使用本帧同步批次。请求随组推进、取消、超时或会话清理释放；视图失效或切换时失败。录制和信号翻录依旧采集实际业务事件，按需标记由场景作者显式配置。

`signalGroups` 的 `observed` 保留各组实际收到的事件，包括动画事件。`consumed` 记录本组匹配的事件、到达组和经过时间，`pendingCounts` 列出仍未匹配的非动画事件次数。尾组使用同样的等待规则，并保留 100 毫秒的收尾观察。最终剩余的非动画事件按名称和次数列入待复查报告。

自动和手动回放都先一次提交完整文档，再读取原生进度。`journal.script.start` 接受 `document`、`manual`、`captureSignals` 和 `sourceDirectory`；旧客户端额外发送的未知字段不改变回放规则。手动单步的继续请求只授权执行下一项。
独立截图或 DB 的比较仍由 Python 工具完成，原生回放收到该检查的判定后才推进。
`journal.entry.execute`、`app.db.serialize` 和 `app.screenshot.capture` 继续供录制和非回放诊断使用。

主动编写的场景统一放在 `tests/TestAssets/scenarios/`，不再给每个场景配专用 Python 脚本。
`capture.db`（dbInstanceId）只保存原始完整序列化字节，不作为验证 Action 发给 C++。
UI 操作不使用业务属性断言或查询接口；默认命名目标找不到或输入派发失败，该条目直接失败并停止执行。
严格回放在全部操作通过且无待复查项时，即使没有截图或 DB 比较也判为 `passed`，比较数量仍为零。翻录和仅采集 DB 或无基准截图的运行保持 `not_verified`。候选采集把旧校验条目转换为采集操作，使用普通回放等待规则。正式场景继续按声明的验证方法验收。

窗口、弹窗和异步界面从真实生命周期上报事件。将录制得到的标记放在触发操作与依赖它的下一步之间，例如 `#smoothui.fileBrowser.ready`。窗口实际可交互时上报打开完成，关闭或淡出完成时上报 `closed`。每次生命周期各上报一次。App 的业务完成事件由对应的 Action 或页面上报。
路径预览在首帧已经显示、加载遮罩实际退出后上报 `#print.workspace.loading.preview.ready`。需要检查预览画面的场景使用该次加载的实际完成事件。
切片通知层由 SmoothUI 记录 `#geoplatform.notificationOverlay.opened` 和 `#geoplatform.notificationOverlay.closed`。退出事件以通知淡出后的实际可见状态为准。
顶部成功提示通过 `#geoplatform.infoBarOverlay.success.opened` 和 `#geoplatform.infoBarOverlay.success.closed` 记录，关闭事件在退出动画完成、提示移除时上报。

生命周期和业务事件使用同一套信号组。场景应把同一组依赖的异步事件标记连续放在依赖它们的输入、截图或 DB 比较之前。

窗口和弹窗的 `objectName` 是标记来源。App 使用 SmoothUI 的窗口、弹窗和 Qt 对话框组件，事件由库统一上报。窗口在首帧和隐藏时上报，弹窗在打开和退出过渡完成时上报，Qt 对话框按平台对话框的可见状态上报。Journal 从进程启动时接收事件，首个会话取走暂存事件并继续接收实时上报。截图和 DB 继续沿用原有比较规则。
SmoothUI 取色控件的内嵌弹窗使用控件名加 `.dialog`，区分打开取色和取色完成后退出弹窗。
SmoothUI 组合框的下拉层使用控件名加 `.popup`，打开事件在下拉动画完成后上报。

只需要保存截图时，JSON 直接使用已有 `action`，code 为 `screenshot.capture`，
params 例如 `{"filepath":"screenshots/all.png","notify":false}`，不新增截图 Action 或条目类型。
资产准备将相对 filepath 解析到本次结果目录，原生回放调用现有 Action 保存；
检查文件生成且非空后，把图片链接加入报告。已存在的指定文件会拒绝覆盖，避免旧图被误当本次证据。
这只验证截图落盘；预览画面是否正确仍由调用端判断，已有 `verify.screenshot` 用于可信基线比较。

## 按 objectName 操作控件

Journal 的 `input.mouse / input.key / input.wheel`
可指定 `payload.target`，按 objectName 搜索窗口 QObject 子对象及 Qt Quick 视觉子项，并直接向控件投递事件。
可用 `window.objectName` 限定窗口；找不到、重名、隐藏或禁用时明确失败，不取第一个候选。
视觉子项遍历覆盖被 Qt Quick 重挂到 overlay 的 Popup 内容。
这不是屏幕命中测试：直接投递不验证控件是否被其他控件遮挡，也不证明业务结果正确。
命名控件的 touch、drag/drop 暂不支持，会明确拒绝，不偷偷改为给窗口发送。

例如向按钮中心发送一次按下（点击还需要对应的 release）：

```json
{
  "atMs": 0, "kind": "input.mouse",
  "payload": {
    "target": "your.button.objectName",
    "event": "press", "button": 1, "buttons": 1
  }
}
```

鼠标的 `position` 是目标控件的**局部逻辑坐标**；省略时取控件中心，scene/global 坐标由应用计算。
拖动使用正常 press → move → release 序列，不直接修改 value 或调用 onMoved。
RangeSlider 的手柄 Rectangle 只负责显示：应向 RangeSlider 发送事件，按下位置取所选手柄中心在 Slider 内的坐标。

GeoPlatform 首批命名对象：主窗口 `geoplatform.main`；层面板 `slicing.preview.layerPanel`；
滑块 `.slider`、手柄 `.firstHandle`/`.secondHandle`、范围文字 `.rangeText`（均以前述面板名称为前缀）。
其他控件需要显式设置稳定 objectName；此改动没有给整个应用所有控件批量命名。

Python 客户端的 `send_mouse/send_key/send_wheel` 支持 `target=`。
`input.mouse` 是录制与手写场景共用的事件类型，不是验证指令。物理录制当前保存窗口和坐标；
命名输入使用同一执行器，但不根据窗口坐标猜测控件或自动补充 target。

例如在已连接的 client 上获取数据：

```python
db = client.serialize_db(db_instance_id)
image = client.capture_screenshot()
```

这两项只是取数。没有预期或可信基线时，不自动判业务通过，也不把本次实际数据当作历史预期。
直接截图和 DB 取数的数据验证仍由调用端负责。按需呈现标记由回放信号组调度。

## Session 目录

```text
Journal/
├── recordings/
│   └── session_YYYYMMDD_HHMMSS_mmm/
│       ├── events/Journal.gpjournal
│       ├── screenshots/baseline_*.png
│       └── metadata.json
└── playbacks/
    └── session_*/
        ├── execution_result.json
        ├── application.log              # 会话启动应用时
        ├── reports/                     # DB 字节及比较结果
        ├── screenshots/screenshot_*_{actual,diff}.png
        └── verification_report.html
```

Journal 执行器的完整回放和单步结束均只生成一份 `execution_result.json` 和对应 HTML 报告。
App 正式场景还在执行结果外生成 `case_result.json`、`case_report.html` 与汇总。
本轮开始时读取并计算源文件哈希。路径物化使用这份输入，执行中修改源文件不改变本轮文档。
中间层先完成连接清理、进程处理及日志收集，再调用公共结果函数生成 JSON/HTML；步骤通过但清理失败，最终结果仍失败。
结果目录命名和创建、普通与外部会话的信息读取均由现有 SessionRepository 统一负责。
只识别会话目录中的 `events/Journal.gpjournal`，不回退读取根目录 Journal；回放结果无需包含 Journal。
录制产生的 `events/Journal.gpjournal` 和截图基线保留在录制会话中。

## 工作台命令行参数

```text
--application FILE   A 电脑上的实际可执行文件
--app-root DIR       提供统一验收入口与测试资产的 App 源码目录
--assets DIR         显式测试资产目录，默认使用 App 的 tests/TestAssets
--exports DIR        A 电脑上 App 实际导出目录
--output-root DIR    回放结果保存目录，默认沿用应用目录
--listen ADDRESS     网页监听地址，默认127.0.0.1；局域网指定受信任网卡的 IPv4 地址
--port PORT          网页端口，默认 8765
--no-browser         启动后不自动打开本机浏览器
```

截图比较的 `region` 使用物理像素矩形；`regions` 可声明多个矩形的并集，两者互斥，所有目标来自同一捕获帧。
`tolerance` 是选定像素的最低匹配比例。`maxChannelDifference` 默认为0，显式声明时为0～255的整数；仅各RGBA通道差值均不超过此值的像素才匹配。
大小不一致、非法/越界区域仍失败；报告保存冻结的expected、完整actual及只标红选定区域不匹配像素的diff。
这些参数应由具体目标及重复性测量确定，并保留错误状态对照，不能通过更新参考或放宽参数隐藏错误输出。

For stochastic 3D render checkpoints only, `blurRadius` optionally applies a Gaussian filter of 0–2 physical pixels to both comparison inputs before the declared channel limit and region mask. It defaults to 0. Full expected/actual PNG evidence stays unfiltered, and the report records the radius. Establish scene-specific limits using repeated correct frames and genuine wrong states; do not use filtering for UI text or numeric fields.

### DB 数据读取

App 通过既有 `setDbStateProvider()` 提供一个 DB 属性读取入口。
`serialize_db(id)` 沿用原有协议；返回的格式标识用于核对数据，不能代替字节比较。
`capture.db` 只保存数据，`verify.db` 必须与已审阅标准比较才能完成 DB 验收。
