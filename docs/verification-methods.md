# 场景验收：DB 或标准截图

## 两种方式

| 类型 | 场景目标 | 比较依据 |
| --- | --- | --- |
| `db` | 导入、编辑、配置、涂色、撤销重做等数据结果 | 正式 `verify.db` 比较实际 DB 序列化与标准 DB |
| `screenshot` | 面板、弹窗、布局、图层显示和渲染外观 | 正式 `verify.screenshot` 比较实际画面与标准截图 |

每个场景声明一种主要验收方式；其中每个截图步骤仍必须通过标准截图比较。
DB 和截图检查共同决定结果，DB 通过不能抵消截图失败或缺少截图标准。
原生 CTest、G-code 文件检查和校准观察记录检查保留各自证据，不代替 DB 或标准截图验收。
自动场景不以“人工专项”作为验收方式。标准在建立时核对独立预期，后续由正式比较器自动判定；
未保存标准或未配置对应比较点的场景就是未完成，不能计入已验收覆盖。

## 场景定义

metadata v3 的 `verification.requiredMethods` 只允许单项 `db` 或 `screenshot`。
`acceptanceTarget` 写明具体检查对象和目标，`Journal.gpjournal` 保留正式输入及检查点。
每个场景保存自己的标准数据，共用 Journal 的获取和比较代码，不配置脚本路径或自定义命令。

录制标准前先审核目的、实际步骤和观测能力；默认业务范围和检查点见
[Journal 业务回归场景](regression-scenarios.md)，已落地用例的实际检查点以选定资产中的 Journal 和 metadata 为准。
资产预检通过只证明格式和引用可用，不证明选用的 DB 或截图能验证业务目标。
先确定具体的独立预期、必要的中间状态和错误对照，再采集标准；不按场景数量机械补基线。

DB 检查点沿用 `verify.db`，格式为 `transdb.cereal-portable-binary.v1`。
当前接口按实际 DBInstanceID 获取单个对象的完整属性存储，不代表整个文档关系图。
现有 `app.db.serialize` 按 ID 返回该 DB 的原始属性字节；App 不另行定义一份工程字段投影。
多个 DB 使用多个检查点。该接口不自动遍历文档，也不代表已覆盖 VTK 网格等属性存储之外的数据。
有准确标准时才使用 `verify.db`；只有 `capture.db` 的场景仍缺少 DB 验收，不能判为通过。

异步动作被接收不代表业务完成；结果通过已有 DB 或截图比较检查，缺少标准时保持未验证。
`file.import` 的分派成功不代表具体 `project.import` 任务已完成；终态断言也不能替代 DB 门禁。

对象 ID、初始化配置及关联对象必须随场景说明。场景 DB 标准由检查点的 `baselineId` 选择对应的 `.bin`。

核对实际序列化内容：`SlicingConfigDB` 不包含校准的全部活动参数和观察记录，
不能以其 `ActiveRevision` 变化证明流量、PA、温度或回抽值正确。
`ToolpathPreviewDB` 的运行期层、线段和统计也不能由普通属性字节推断。
一个对象的标准无法证明文档对象数量、对象不存在或整个归属图；这些目标复用对应原生检查，Journal则明确其可比较目标。
现选方法无法观测主要目标时，先重写验收定义，不能通过录入当前状态制造覆盖。

## 共用 Journal 的基准解析

- `scenarios/<case>/events/Journal.gpjournal` 是该场景唯一的共用源 Journal。它保存操作、等待信号和检查点，
  截图及 DB 检查点在 `payload.baselineId` 中保存带扩展名的稳定标识。截图基准位于 `baselines/screenshots/<case>/<platform-or-common>/`，
  DB 基准位于 `baselines/db/<case>/<platform-or-common>/`。已有且适用的 Mac 基准初始放入 `common/`。
  `macos/`、`windows/`、`linux/` 仅保存各自经核实有差异的覆盖文件。
  `baselines/manifest.json` 按场景登记候选文件的资产相对路径、字节数与 SHA-256。
- 按检查点先查当前执行平台的候选，只有该文件确实不存在时才查 `common/`。平台文件已存在但不可读、
  格式无效、仍是 Git LFS 指针或 SHA-256 与声明不符，预检就报错。选中标准后，正式比较不符即失败，
  不再尝试其他标准。两处均缺时，预检报出场景、检查点及尝试过的两个路径。`common/` 中被选中的文件也须通过同样的校验。
- 回放前生成正式运行时 Journal。将选中的 `.bin` 字节填入 `verify.db` 的 `expectedSerialized`，
  沿用 `transdb.cereal-portable-binary.v1`、现有部署资源绑定和完整字节比较。
  `verify.screenshot` 及正式回放的 `screenshot.capture` 在运行时继续通过 `payload.baseline` 使用选中的图片。
  报告记录源 Journal 的路径与 SHA-256，以及各检查点实际选中的基准路径与 SHA-256。

## 标准截图比较

截图检查点沿用 `verify.screenshot`，正式回放中的 `screenshot.capture` 同样需要独立认可的标准图。
正式截图按 `.gpjournal` 记录的 Qt 逻辑客户区（包含自绘 AppBar）回放，未记录尺寸则使用 App 默认设置。
原始 PNG 按运行时 DPR 采集。主题、语言和适用平台由场景约定。
基线的 DPR/imageSize 记录其来源；宽高必须与实际截图一致，不做缩放补偿。
未绑定标准的截图不能通过，也不会自动把本次图片变成标准。

正式回放统一比较原尺寸整图的 RGBA 像素，包括 FPS 显示区域；任一像素不同即失败。
没有按窗口尺寸、DPR 或场景文件名启用的排除区域。原始标准图与实际图不修改。

历史 `region/regions`、`tolerance`、`maxChannelDifference`、`blurRadius` 字段仍可读取，
但不能缩小或放宽正式验收。原标准图片保持不变；diff 标记整张原图的差异。
截图不能用黑图、其他窗口或错误输出作为标准。

截图保存后立即提交后台线程池，前台继续输入和下一个场景，不等待图片解码或像素比较。
比较结果直接写回对应步骤的 comparison 字段；未完成为 pending，完成为 passed/failed。
整批回放结束后收齐比较结果，再确定最终状态及退出码。缺标准、尺寸不一致和比较异常均失败。

Windows/macOS 的字体、原生 DPR 和 Qt 版本可能不同。归入 `common/` 的现有 Mac 标准须随目标平台的
真实回放验证适用性。平台覆盖由独立预期核实，Mac 的通过结果仅对应其实际运行的候选和环境。

数值输入结束后应通过正常输入移走焦点，避免闪烁光标进入标准。
不能通过新增排除区域、涂改标准或放宽阈值消除差异。
macOS/Windows 使用应用窗口自身的渲染帧采集，避免桌面窗口切换动画和其他应用混入图片。

## 本轮建立标准的过程

先执行场景并采集候选 DB/截图，按明确业务要求核对，再保存标准文件及来源、哈希和审阅依据。
随后在新的 App 进程中重放，使用已有比较器验证；同时用有意错误的 DB/图片确认比较能拒绝错误结果。
没有标准时继续补标准，不把“没有标准”当作验收完成，也不把候选输出自动批准。

`capture.db` 只采集 DB，不能单独产生通过结论。`screenshot.capture` 在正式回放中必须绑定并比较标准；仅显式候选采集模式禁用比较，并保持 not_verified。
`--list` 同时列出资产状态、验收类型与缺少的检查点；当前结果以实际运行的 case_result.json 为准。
历史六类方法的 v2 报告保留原文，不能解释为 v3 的 DB/截图通过。

## 结果

执行、清理和该场景的全部正式比较通过才判 passed；实际不符判 failed。
缺少检查的诊断回放仍为 not_verified，错误输入或缺文件在启动前明确报错。
DB、图片的 expected/actual/diff 和原始 Journal 报告保存在统一运行目录。
截图比较在抓取实际画面前将标准图复制为本次结果的 `screenshot_<序号>_expected.png`，
并与该副本比较；后续更新仓库基线不会改写历史报告的 expected。
DB 同样保存每个检查点的 expected/actual 原始字节及比较哈希。
P3 的原有文件检查标为 supplementalResults，不能让缺少 DB 比较的场景变成 passed。

业务目标及计划检查点与已运行结果分别维护；不能用清单条目数代替固定候选的计划、执行和通过数。

Action 终态由 ActionManager 根据实际调用的 `ActionState` 和异步 `completeInvocation()` 发布。原生检查同时验证真实 Action ID、invocation ID、结果、取消及一次性的退出清理。对于保留交互激活的 Handler，还需检查连续调用的独立终态和最终退出时的路由释放。

当真实终态事件发生变化时，使用 Journal 翻录入口执行原操作和原始 `atMs`，采集新的信号序列。忽略旧信号标记，保留原操作、检查点及正式标准。初始化场景写出的配置按批次工作流传给后续场景。翻录结果经过正式严格回放和 DB/截图比较后才能作为回归验收结果。

## 批次截图对照：辅助查看

App 批次系统在正式回放之外生成 `screenshot_review.json`，由 `tools/journal/journal_server.py` 的网页工作台
展示每个检查点的标准图、本次图和执行器生成的差异图。它属于批量回归结果查看能力，不增加 Journal
验证方式，不把 `verify.screenshot` 改成只采集。没有标准、缺图、尺寸不兼容和未运行均明确显示。

正式自动比较始终使用完整原图进行严格像素比较，原始尺寸不一致即失败。
新回放的报告直接复用执行器的判定与差异图，不重新比较图片、不做 OCR。
尺寸不同仍可查看原图，不缩放比较；没有执行器比较结果时，报告只展示已有采集证据。
已保存的历史报告仍可查看原有图像和人工备注；查看器不改正式验收结论，也不更新仓库基准。
