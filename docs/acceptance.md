# 应用验收架构

## 仓库与所有权

测试资产唯一来源为 [GeoPlatform-TestAssets](https://github.com/dezbracaty/GeoPlatform-TestAssets)。
App 使用独立 Git/LFS 检出 `tests/TestAssets`，在完整宿主中对应 `App/tests/TestAssets`。通过同一个 CMake 模块显式传入 `TEST_ASSETS_REF` 准备资产，原生测试和 Journal 使用就绪的检出。
普通构建和仅启用 `GEOPLATFORM_BUILD_SDK_CHECKS` 的构建无需获取测试资产。
资产仓库只拥有模型、Journal、metadata、预期、基线、格式和确定性生成器。

App `tools/acceptance.py` 拥有业务验收编排与最终结论；`tools/acceptance_checks.py` 拥有产物检查。
App `tools/journal/` 是 Python 客户端、网页服务、启动/握手、输入回放、DB/截图比较、清理和
执行报告的实现随 App 一起版本化。正式测试通过 CTest 发起。
SDK 的 C++ JournalSystem 提供应用端服务、输入执行和原始数据接口；Python 工具不随 SDK 发布。
Windows 和 macOS 的 CMake 回归入口为 `cmake --workflow --preset regression`。CMake 构建被测程序并运行原生测试。即使原生测试返回失败，CMake 仍会启动本机 Journal Server。默认选择全部场景，macOS 可显式选择场景。Server 使用自动分配的本机端口，结束后关闭，结果保存在 `output/regression/`。仅当原生测试和本次非空全量 Journal 逐项通过时，CMake 返回 0。零场景、显式选例或部分执行均不能通过。任一阶段失败时在汇总后返回非零。

Windows 回归在所选 App 的 `build-regression/` 中构建和测试。macOS 从该目录调度到本机架构的 `release-<架构>`，原生测试使用 `build-<架构>-Release/Testing/`。
App 的文档、模型、切片及界面基础检查由 `App/tests/AppCheck.cpp` 和
`App/tests/DesktopCheck.cpp` 维护。产品盘面和 Filament 拾取通过公开渲染会话验证，
按可用后端注册。Navigator 检查通过公开 Render QML 模块验证真实输入。
共享模型夹具 `TestModelGraphFixture.hpp` 也随 App 维护；
宿主测试引用该文件，不保留副本。宿主实现的私有检查仍由 `Core/tests` 维护。
TestAssets `main` 当前提供原始模型和测试夹具。用于正式验收的场景、输入及基准由选中的资产提交提供。

场景验收只提供 DB 对比和标准截图对比两种方式，具体约定见
[验证方式与复用契约](verification-methods.md)。注册表由 App `tools/verification_methods.py` 唯一维护。
CTest、Python、Journal 是执行入口；资产预检与操作回放成功不单独构成业务正确性证明。

## 默认业务回归范围

[Journal 业务回归场景](regression-scenarios.md) 是默认场景的设计清单，集中维护用户操作和可观察的业务检查点。
一条场景围绕一项可独立执行的用户任务组织，可包含多个检查点；互斥结果分别运行。
文档规划不等于场景已入库或验收通过：实际范围由所选 TestAssets 提交中的活动场景决定，
正式通过以对应候选的报告为准。Journal 跳过零场景时，应报告计划与执行均为 0，不能称业务回放通过。

## 输入与场景契约

`catalog.json` 引用模型清单；模型清单记录稳定 ID、来源、单位、字节数、SHA-256 和独立预期。
迁移保留原始模型字节；大型导入 STL 使用 LFS，检查时必须是真实文件。
每个场景固定为 `scenarios/<id>/events/Journal.gpjournal` 及 `scenarios/<id>/metadata.json`。
CTest 按这个文件名发现场景。`.gpjournal` 的内容沿用 Journal JSON 格式。
共用源 Journal 保留平台无关的操作、等待信号和检查点，以基准标识引用截图和 DB 标准。
正式验收入口在运行前解析这些引用并生成运行时 Journal，保留原有事件标记，
沿用现有 RPC、输入调度和业务检查。共用源 Journal 属于场景资产声明。应用原生打开的 `.gpjournal` 属于可直接
回放的运行时格式，继续由原生入口处理。正式回归从场景 `metadata.json` 读取进程设置，并从批次初始化配置复制独立的配置根。

metadata v3 声明 `id/name/testPurpose/scope/inputs/unverifiedScopes/verification.requiredMethods/acceptanceTarget`；
有自动产物检查的场景还声明 `artifacts/checks/expected`，字段由验收执行器校验。

校准的保存/采纳结果可声明必需的 `calibration-observation` 补充检查，`artifacts` 为 `[]`，
独立预期放在 `expected.calibrationObservations`。执行器按记录和执行结果中的 `applicationPid`
核对创建进程，只读取本次运行开始后由该进程生成的校准记录；缺少进程身份时不能验收。
随后核对任务身份、参数、观察值、目标材料及采纳状态，并归档到结果的
`artifacts/calibration/`。每轮预期对应一份新记录；旧记录不能使保存操作通过。
完成弹窗中的记录文件名包含随机 UUID，不适合固定像素标准；保留保存输入，关闭该弹窗后
拍摄稳定的后续界面，保存结果由记录检查验证。其余截图仍须整图精确比较。
模型通过 `namespace/id` 引用。Journal 实际导入路径必须与声明一致，且不能逃逸资产目录。
生产 Action 创建的模型记录 Action 和完整参数，并与 Journal 核对。
模型几何预期来自解析构造；任务预期来自明确业务要求，不能直接采纳当前错误输出。

## 跨平台场景迁移

1. **先在 Mac mini 验收。** 新增场景先在 Mac mini 建立。迁移既有场景时保留场景 ID、业务目标、操作、等待信号和检查点。
   将经核对仍适用的原 Mac 基准按 [共用 Journal 的基准解析](verification-methods.md#共用-journal-的基准解析)
   放到 `common/`，保留原字节、来源和哈希。固定 App 与资产，通过 Mac mini 的工作台核对 DB、截图和声明产物。
2. **在对应真实平台验证动作和信号。** 在一份源 Journal 中统一可复用的真实输入、等待信号和观察点，
   保持原业务断言。已有平台动作或信号不同的场景，需在对应平台工作台实际回放并验证统一后的动作与终态，
   才能标记为共用。仅调整基准目录不能证明该平台回放通过。
3. **按检查点维护基准。** 使用独立预期核实截图或 DB 的平台差异，仅把确需覆盖的文件放入该平台目录。
   如需采集，按 [Windows 基准采集](#windows-基准采集) 核对原始文件，再以正式比较复跑。
   同步资产分支时使用同一份源 Journal，同时同步实际依赖的模型、清单及 LFS 实体。
   按平台记录 App 和资产 SHA、场景 ID、差异依据和正式报告。

依赖资产的 CTest 在启动前校验就绪检出的 Git SHA 和已登记的 LFS 文件。准备资产时，在脚本的 `-P` 前传入 `-DTEST_ASSETS_REF=<branch-or-full-sha>`。未传 ref 时只做本地预检。工作流默认选择 `main`。正式回归默认选择全部场景时，已就绪的 TestAssets 经发现确认没有活动场景，正式 CTest 返回失败，`summary.json` 仍记录 `status=skipped`、`skipReason=no_scenarios`、计划 0 项和执行 0 项。此时无需场景 catalog。显式场景选择仍要求所选 ID 存在。只要发现了场景，就仍须满足源 Journal、metadata、catalog 和基准等执行条件。工作台可对已有目录录制及查看结果。

Journal 网页工作台发起回放时，通过 `/api/run` 的 `compactEvidence: true` 启用精简证据。每轮尝试结算后保留结果和检查记录，清理已通过检查的临时截图、DB 文件和完成验证的导出副本。Windows 在清理已通过的截图前完整解码实际 PNG，并核对图像尺寸、哈希和显示配置。失败检查已有的附件按尝试保存在 `<run>/failures/<stage>/<id>/`，复测通过后仍可查看首轮失败的报告及附件。

直接运行 `tools/run_acceptance.py` 时使用常规结果布局，保留回放图像、DB 证据和已归档的声明产物。需要串行复测时传入 `--recheck-failed-serial`。主动录制、基准采集和显式导出继续使用各自入口。

每个平台的全量范围由冻结后的 TestAssets 提交和 `discover_scenarios()` 决定。
迁移期间，各平台的活动清单可以不同。分别以计划场景和实际验收结果核对覆盖。新增或迁移场景的通过记录
来自包含该场景的固定候选，历史通过结果按原资产 SHA 保留。Windows 场景迁移及复跑待相应阶段执行。

## 统一入口与处理顺序

正式 `--application`／GUI 新进程回放由 `JournalExecutionSession` 统一设置
`GEOPLATFORM_JOURNAL_SESSION=1`。`SliceSettingsBridge` 因此不读取或保存用户记忆的
机型、喷嘴、打印机／工艺／耗材选择；启动选择为空时从 `Flashforge AD5X / 0.4`
默认配置开始，切机时也不读取用户记忆的该机型配置。用户日常保留A500不会成为此入口的起始机型。
场景中的P3、A500或项目自带机型由原有真实操作／工程导入建立，不能把最终目标机型统一提前到所有场景开头。

这层保护只在独立回放进程中建立；手动打开 `.gpjournal` 时不能假设已忽略当前机型。
需要特定起始状态时，应先通过业务输入建立并核对。场景的 `applicationEnvironment` 由正式执行器应用于独立进程；metadata 中的说明文字本身不是切机动作。
机型、喷嘴和预设下拉优先按控件objectName定位，键入完整显示名称并用Return确认，随后以已有DB／截图检查实际选择。
具名鼠标输入可不写position，由执行器取控件中心；不得用列表第N行的屏幕坐标代替具体选项身份。
既有P3等场景已采用文字＋Return。3D视口拾取及不能文字检索的虚拟图例，应按各自真实交互处理，不混同为机型下拉。

不要为已有统一启动保护给每份Journal机械添加重复切机，从而改变首次打开、取消切机或工程恢复的覆盖。

`tools/run_acceptance.py` 同时支持完整宿主和独立 App，默认加载本 App 的 `tools/journal/`，
不依赖完整宿主或另外配置工具目录。`--journal-tools` 仅用于显式选择开发中的另一份工具，
实际工具来源仍写入报告。工作台默认 App 根目录由自身位置确定；正式 CLI 与 Web 工作台共用同一验收入口。
共用 Journal 迁移在该入口统一加载源声明、预检基准并生成运行时 Journal，沿用现有 Session 与比较器。
宿主旧 `ThirdParty/JournalSystem/tools` 仅保留命令行转发，不再维护一套模块。

1. 校验场景格式、模型文件可用性和字节数、输入对应关系、检查器和输出声明。
2. 解析每个检查点的标准，记录资产、App、源 Journal、metadata、模型清单中的声明、执行/验证代码与程序/已部署库的来源。
   共用场景的报告还记录源 Journal、实际选中的每项基准及生成的运行时 Journal 的路径与 SHA-256。
3. 调用正式 `JournalExecutionSession` 启动独立实例并完成回放与清理。
4. 核对全部步骤和输入哈希；检查声明产物是本次运行生成，归档并核对复制前后哈希。
5. 按固定注册表调用公共检查器，并汇总每类必需方法的结果；metadata 不能提供任意脚本或 shell 命令。
6. 输出每项检查、场景最终结论与批次汇总。每次输出目录必须是新目录。

Journal Web Server 默认并行数为 3，可通过 `--parallelism` 或批次启动前的网页输入配置。单例失败仍继续队列；清理未确认时保留涉及的暂存目录并记录位置。首轮结算后，只有待复查用例进入最多两轮串行复查，第二轮只处理仍未清项；首轮硬失败、pending、取消和清理失败不加入复查。各次结果保存到 `<run>/<id>`、`<run>/serial-recheck/<id>` 和 `<run>/serial-recheck-2/<id>`，`attempts` 保留原始结果。复查通过另标 `outcome=passed_after_recheck`。共享程序或部署依赖变化会阻止基于不同候选继续复查。CLI 定点默认串行，传入 `--recheck-failed-serial` 才启用复查。

公共检查器 `gcode-job` 参数化检查层数、立方体尺寸、喷头高度段、耗材、多喷头配置、裙边/擦料塔、
打印区、温度等待、挤出截面积和包内外 G-code 一致性，作为既有专项检查单独记录，不满足 DB 或截图验收。
DB 与截图验收分别复用正式 `verify.db` 与 `verify.screenshot`，入口自动纳入方法结果。
该检查器验证软件刀路，不验证固件宏和实机打印。

## 结果目录与判定

所有活动场景统一放在 `scenarios/<id>/events/Journal.gpjournal`，旁边必须有正式 metadata。
CLI 和工作台共用 `session_repository.discover_scenarios()`；发现其他位置的 Journal 或缺少
Journal 的顶层 metadata 时直接报错，不能静默漏项。
共用场景只登记一份源 Journal。输入文件放入模型目录并登记目录清单。

```text
<run>/summary.json
<run>/report.html                      批次结果与证据索引
<run>/screenshot_review.json           辅助逐图对照清单
<run>/review-decisions.json            可选人工备注，与自动结果分开
<run>/<case>/execution_result.json       Journal 原始结果
<run>/<case>/verification_report.html    Journal 原始报告
<run>/<case>/application.log
<run>/<case>/screenshots/
<run>/<case>/artifacts/                  本次实际产物
<run>/<case>/reports/                    业务检查证据
<run>/<case>/checks.json
<run>/<case>/case_result.json            场景业务结论
<run>/<case>/case_report.html
<run>/<case>/review/                   冻结的截图证据和执行器差异图
```

内部结果引用使用相对路径。`case_result.json` 是业务结论唯一来源；HTML 与汇总引用该结论。
预检阻塞时没有虚构的 Journal 执行文件；执行路径为空并保存具体原因。
结果记录源码提交和 dirty 状态，同时保存关键文件哈希；未提交验证也可以追溯到实际输入。
v3 结果用 `verificationPlan` 和 `methodResults` 记录所选的 DB/截图验收，专项文件结果另列 `supplementalResults`。

| 状态 | 条件 |
| --- | --- |
| `passed` | 执行及清理成功、步骤完整、全部必需方法均有对应必需检查且全部通过 |
| `failed` | 执行/清理失败、运行后缺产物、使用旧产物、收集时变化、取数异常或专项产物检查失败 |
| `needs_review` | 完整执行及清理成功，但有效 DB/实拍比较仍有差异，或尾部有未消费额外信号 |
| `blocked` | 启动前缺资产/实体、输入损坏、场景声明错误、未知检查器或缺程序/输出目录配置 |
| `not_verified` | 已执行但缺少任一必需方法的检查，或必需检查未完成 |

Journal `acceptance` 原样保留。只有对应的正式 DB 或截图检查完成后，场景才能通过；专项文件检查不能补出通过。
无断言的老场景迁移后仍为 `not_verified`，不能因 JSON 存在、截图保存或程序退出正常判通过。
批次任一执行失败则失败，其次为阻塞、未完成比较、未验证、待复查，全部验证通过才为 passed。退出码按执行和严格验证入口分别解释，见下文。

## 使用与扩展

完成有效实拍或 DB 取数并实际比较后的差异使用 `needs_review`（待复查），保留原始失败比较和全部证据并继续执行。全部操作及必需信号完成后的额外尾信号同样待复查，记录名称、次数和到达组；输入、必需信号超时、取数、通信及清理错误仍为执行失败。`pending` 仅表示比较未完成，取消和未验证不计执行通过。

正式队列首轮并行后，最多对首轮待复查的整个用例串行复查两轮。仅未清项进入下一轮；第一轮复查执行失败且清理安全的原待复查用例仍可进入第二轮。每轮保存独立结果并检查程序及输入冻结，完全通过标记为复查通过。JSON 同时列出首轮完全通过、待复查、实际执行通过、硬失败和未运行，以及最终完全通过、待复查未清、执行失败、最终未完全通过和各复查轮统计。

执行器退出码 0 表示执行通过（包括已完成但待复查），1 表示硬失败，2 表示未完成验证。JUnit 将待复查列为验证失败；CMake 正式门禁和合并仍要求最终 `status=passed`，执行退出码 0 不等于全部验收或允许发布。

```powershell
cmake -DTEST_ASSETS_REF='<branch-or-full-sha>' -P App/cmake/thirdparty/fetch_test_assets.cmake
python App/tools/run_acceptance.py --list
python App/tools/run_acceptance.py --list-methods
python App/tools/run_acceptance.py --application build-Release/GeoPlatform/GeoPlatform.exe --cases <scenario-id> --exports "$env:USERPROFILE/Downloads/GeoPlatform/Gcode" --output build-Release/Testing/AppAcceptance/new-run
```

网页默认场景目录也指向资产仓库。勾选回放通过上述共享入口执行指定场景；
录制页的诊断回放显示 Journal 原始验收，不能替代正式场景的 `case_result.json`。

已有旧子模块检出可以直接复用。若 `tests/TestAssets/.git` 是指向 App Git 元数据目录下 `modules/tests/TestAssets` 的文件，请连同宿主的 Git 元数据一起保留。脚本模式同样接受 `-DGEOPLATFORM_TEST_ASSETS_SHA=<full-sha>`，参数放在 `-P` 前。已有检出版本不符时，先保存改动，再用 Git 手动切换版本。

工作台默认将结果保存在所选可执行文件旁的 `Journal/playbacks/session_…/`；macOS 即
`GeoPlatform.app/Contents/MacOS/Journal/playbacks/`。CLI 的 `--output` 覆盖本次保存位置。
批量结果在批次目录下按场景 ID 分目录。迁移后的标准图片按检查点的基准标识从资产仓库解析，
路径规则见 [共用 Journal 的基准解析](verification-methods.md#共用-journal-的基准解析)。
未迁移的场景仍按 `payload.baseline` 相对源 Journal 读取。历史回放目录用于查看已冻结的证据。
比较器先冻结为本次 `screenshots/screenshot_<序号>_expected.png`，再与同目录
`screenshot_<序号>_actual.png` 比较并生成 `screenshot_<序号>_diff.png`。

批量回归使用 `--cases all`，串行执行全部场景，逐项保存状态；取消后保留已完成和未运行项。
多场景导出自动隔离到 `<exports>/<批次目录名>/<case>/`，避免相同文件名相互覆盖；
单场景仍直接使用传入的导出目录。结果目录必须新建，不能复用上次目录。

录制、场景与批次结果统一由 Journal 网页工作台查看。从 App 根目录执行：

```sh
python3 -m pip install -r tools/requirements.txt
bash tools/journal/run_gui.sh --application /path/to/GeoPlatform
```

服务电脑负责执行与保存结果，其他电脑通过浏览器访问。默认只监听本机。可信局域网访问可通过 `--listen` 指定服务电脑的局域网 IPv4 地址，浏览器直接进入工作台。无需 Tk。详见 [工作台说明](../tools/journal/README.md)。

CLI 的自定义输出目录通过默认回放目录下的 `latest-result.json` 记录位置；该文件只用于定位，结论仍读取原始结果。最近结果包含单场景、整批和直接回放。网页支持截图原尺寸同步缩放拖动、原始差异、DB完整字节及文件证据；缺图、比较中、未运行和清理失败保留真实状态。严格结果不能人工改通过。候选人工意见另存 `review-decisions.json`，绑定原始图像哈希。

增加场景先确定数据验收还是画面验收，再补对应标准 DB 或标准截图，复用现有比较代码。
截图基线需要独立审批与平台/DPR/主题来源。实机结果不属于本轮场景验收。

严格自动回放按每步信号组选择等待方式。含必需非动画事件或动画停止依赖的步骤在依赖满足时立即派发；空组和只有动画开始标记的步骤按原始 `atMs` 间隔派发。

截图确实依赖已提交的 DB 更新呈现时，可在对应操作的信号与截图之间显式加入一次 `#render.frame.presented`。当前组的其他事件和动画停止依赖满足后，回放请求当前活动的文档视图渲染，等待该请求之后完成 DB 同步、并由 Qt 实际呈现的帧。视图失效、切换、无可用视图或等待超时会导致该组失败。此标记仅在需要该同步边界的组使用。
慢检查完成判定后才继续回放，后续需要保留的间隔从实际派发时刻计算。录制和翻录保留原始操作及时间点。
同一状态已有 `verify.screenshot` 时，复用其原始实际图作为诊断证据，不再额外安排 `screenshot.capture`。
同一状态、同一基准的重复截图可合并为一次采集；正式比较不读取场景的区域或容差来缩小门禁。
不同状态或重复观察同一区域的时序检查保持独立。
正式截图报告直接复用执行器的标准图、实际图、差异图及结果，不再重复执行感知比较或 OCR。
批量回归在后台串行生成截图辅助报告，前台继续下一场景；退出批次前收齐后台任务并更新最终报告。截图像素比较在独立后台线程池执行，前台截图落盘后继续回放和启动下一场景；只有整批结束才等待剩余比较。结果直接回填原步骤，pending 不能算通过。
调整时序或移除重复采集后，保持原标准图与 DB 预期，核对各检查点的基准标识，并实际回放验证。

## 3MF 的业务验收与样本回归

普通界面的文件选择、拖放和模型库 3MF 导入均由 `ProjectImportHandler` 决定导入方式；
未指定 `intent` 时先显示统一的“打开工程／导入模型／取消”弹窗，`.gcode.3mf` 也不预选方式。
“打开 3MF”按钮只筛选文件，不预选工程模式。脚本显式 `intent` 原样传递；
`project.open` 保留为显式打开工程的 API 别名，调用者提供 `intent` 时以该值为准。

56 个官方原件（22,248,071 字节，51 种内容）位于 `models/three_mf_official/`，原始字节与重复来源路径均保留。
manifest 固定上游提交、下载链接、大小和 SHA-256，许可来源另存 `licenses.json`。
批量读取使用已有 `libslicer_api_tests` 的 `[project-corpus]`，原生行为对照使用
`orca_plater_tests` 的 `[project-orca-reference]`；两者通过 `LIBSLICER_PROJECT_CORPUS` 指向样本目录，
分别遍历 Geometry/Project 入口。前者允许原生拒绝并检查活动配置不被读取污染，后者对照原生读取成功/拒绝、
有效配置及几何转换；这两项不能替代真实 App 的文件选择、交互与视口验收。

`Basic.App.import-3mf` 生成包含两个共享实例的小型 3MF，经 `file.import`、`import_model` 和模型库验证决策，并核对几何导入、独立对象和几何所有权、尺寸、相对位置及撤销重做。正式 GUI 场景和完整工程配置、导出与往返覆盖仍需用现行输入重新建立。

```sh
# 查看场景 ID 和标准准备状态
python App/tools/run_acceptance.py --list
# 按明确的 ID 列表执行，使用新结果目录和实际程序
python App/tools/run_acceptance.py --cases <comma-separated-ids> --application <actual-executable> --output <new-run-directory> --exports <new-export-directory>
```

文件选择和拖放通过正式 Qt 输入回放。`${inputDirectory:MODEL_ID}` 和 `${inputUri:MODEL_ID}`
仅绑定已声明且哈希正确的仓库样本；`${exports}` 绑定保存窗口的位置字段。中断时分别报告计划、完成和未运行项。
正式回归、工作台、CLI 和桌面文件回放统一由 App 从 `.gpjournal` 读取起始窗口尺寸，
即 `geoplatform.main` 含自绘 AppBar 的 Qt 逻辑客户区。App 不接受工具额外指定的回放尺寸。
文件未记录尺寸时用 App 默认设置（目标 1440×960，普通启动按工作区适配）。
文件指定尺寸时还须为原生边框预留工作区。App 在首步前同步设置并核对实际客户区尺寸；尺寸不符则失败，不等待渲染帧。
默认不强制 DPR=1，也不通过缩放补偿重启程序。既有基线的 DPR 不作为启动时强制设置。
`tools/run_acceptance.py` 为串行和并行场景、串行复测的被测进程统一设置
`GEOPLATFORM_BACKGROUND_RENDERING=1`，允许应用失去焦点时继续渲染当前可见视口。
该覆盖不写入渲染设置，也不改变真实首帧要求。macOS 正式回归各阶段统一使用非激活窗口，
不按并行度切换焦点策略；手动回放和重录不受此策略影响。
每个场景及每次串行复测均使用独立的临时配置根和临时工作目录。由候选 App 正常生成配置，
资产 `catalog.json` 的 `initializationJournal` 指向 `initialization/<id>/events/Journal.gpjournal`。
每批普通场景开始前，用当前候选 App 从空配置后台严格回放一次。确认退出并核对 A500 和向导状态已落盘后，
仅将 `GeoPlatform.ini` 和 `slicing/selection.conf` 复制到每个场景和每次重试的独立目录。
初始化 Journal 的截图检查点走同一套基准解析和整图逐像素比较，按初始化 ID 先查平台基准，再查 `common/`。
初始化未通过时不启动场景队列，保留 `.initialization/` 的诊断和未运行清单。配置模板不入库，也不跨批次或平台复用。
场景明确声明 `preconditions.theme`（`light`／`dark`）时，执行器只改本次副本的主题项。
验证首次启动状态的场景使用 `preconditions.configuration: "empty"`，既不复制模板，也不预写主题；
若本批只选择空配置场景，则不运行初始化 Journal。后台回放不会自动弹出向导，初始化 Journal 经帮助菜单显式打开向导。
场景保存的设置和切片临时文件使用本次工作目录，报告保留启动前和退出后的配置文件哈希。
确认应用退出并收集证据后清理该目录。Windows 回放结束后，执行器只终止本次启动的 App。等待 5 秒仍未退场时，
继续在同一个进程句柄上等待最多 15 秒。到期仍无法确认退出时保留该目录，报告本例清理错误，批次继续。
正式截图验收仍比较原始图像，尺寸不同会失败；对照窗口展示原图和执行器已有的差异图。
更新标准仍需核对独立预期、保留原始证据，并在目标环境的新进程中复跑。

App `tools/run_acceptance.py` 拥有 Windows 场景测试的启动环境策略：CLI 和网页场景
测试均通过此入口，对新测试实例显式传入 `QT_ENABLE_HIGHDPI_SCALING=0`、
`QT_SCALE_FACTOR=1`、`QT_FONT_DPI=96`，用于建立 DPR 1 的 Windows 标准。
候选采集也走同一入口。桌面缩放、注册表和用户环境变量不变。
macOS/Linux 保持原生 DPR 行为。

JournalSystem 的 `environment_overrides` 是通用子进程环境参数，不包含 Windows
或 DPR 专属策略。优先级为：继承环境、既有场景环境、默认缩放清理、显式覆盖；
未传此参数时与原实现一致。覆盖仅适用于由 Session 启动的新实例，不能修改已有 App。
批次 summary、case provenance 和原始 execution result 记录本次显式覆盖值。
实际窗口信息仍由既有 Journal 接口读取；DPR 和原始 PNG 尺寸应与新标准一致，
不对原始图像做缩放补偿，也不把截图采集成功当作业务验收通过。

### G-code 与文件包补充检查

输出检查支持原生 XY 平面、相对 I/J 圆心的 G2/G3，核对端点及内部圆弧极值；不支持的
P/K/R、其他平面、绝对圆心和非平面沉积明确拒绝。均匀层的最少层数与 Z 格点由独立源事实、
声明的 UI 层高和原内核中点规则推导；薄模型仍必须生成正确的一个初层。

截图在后台按原尺寸整图逐像素比较；历史区域和容差不再缩小正式门禁。原生对照及输出检查分别报告，不据此宣称
选择状态、全视口外观、完整刀路等价、设备行为或实物打印已经验收。

## Windows 基准采集

复用本入口增加 `--capture-candidates`，在原有 DB、截图检查点采集候选。原场景和标准保持不变，
运行目录 `.declarations/` 保存物化后的执行 Journal；输入、时间点和 entryIndex 不变。
DB 使用已有 capture.db，截图使用已有 screenshot.capture，并进入同一截图复核报告。
执行失败仍报 failed，候选完成报 not_verified，不会自动更新标准。

逐检查点核对业务目标。对于迁移后的场景，确需 Windows 覆盖的经审核原始文件放入
`baselines/db/<case>/windows/` 或 `baselines/screenshots/<case>/windows/`，记录基准标识、来源、哈希及审核依据，
再用原有 `verify.db`、`verify.screenshot` 完整回放。既有 `windows/` 场景子目录是保留原字节的历史资产。
候选目录仅用于审查，报告标为 `candidateCollection`，不能作为回归通过结果。

包含部署资源路径的 DB 场景可声明 `deploymentResources`（`resources/...` 相对路径到 SHA-256 的映射），
并在 `preconditions.applicationDirectory` 保留采集目录。共用场景从选中的 `.bin` 装载预期字节。物化时先验证
当前应用资源哈希，再绑定标准中唯一对应的 `string.utf8` 路径及长度。实际 DB 与绑定后的完整预期逐字节比较，
除绑定部分外的字节保持原样。原始标准及运行 JSON 分别保留哈希。资源缺失、内容变化、未引用或重复路径都报错。
