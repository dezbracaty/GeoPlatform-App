---
name: geoplatform-journal
description: 编写或执行 GeoPlatform 的真实应用 Journal 验收。先明确可观察结果，复用已有场景、输入资产和正式执行器，按现有协议补必要断言并报告真实覆盖。
---

# Journal 应用验收

本技能随 App 保存，Journal 工具随 App 一起交付，实现位于 `APP_ROOT/tools/journal/`。从 App 根目录运行 `cmake -DTEST_ASSETS_REF='<明确选择的分支或完整 SHA>' -P cmake/thirdparty/fetch_test_assets.cmake`，将独立仓库的模型和场景准备到 `tests/TestAssets`；未传 ref 时该脚本只读预检，目录缺失会明确失败，不自动下载。场景入口为 `scenarios/<id>/events/Journal.gpjournal`。通过 `tools/run_acceptance.py` 统一执行及业务验收，规则见 `docs/acceptance.md`。先确认实际工具、场景、被测可执行文件和验证资产；独立 App 默认使用随仓库提供的工具，`--journal-tools` 仅用于显式开发覆盖，不能改用自造私有 RPC 冒充同一验收。

## 明确验收入口

**Windows 和 macOS 的 CMake 回归从 `cmake --workflow --preset regression` 发起。** CMake 使用本次构建的应用和已校验的测试资产，启动本机 Journal Server。提交全部场景。零场景记录 `skipped`（计划和执行均为 0），正式命令返回失败。单例失败后继续，最后汇总原生测试和 Journal 结果。macOS 可显式选择诊断场景，诊断期间正式命令返回非零。`run_acceptance.py` 是共享执行器，其 CLI 用于定点排障。先完成实际候选的配置、编译与部署再测；失败先定点定位、修正和验证，再对最终候选执行全量。已有回放或未保存录制时先检查当前任务，不因耗时长随意取消或重启；零场景、缺项或未结束不能满足完整回归门禁。

独立使用网页工作台时，提供当前可访问的地址，见 [网页工作台](../../../tools/journal/README.md)。CMake 会等待 Journal 的最终结论并输出报告位置，pending 仍不能算通过。

先确定用户要求验证的是输入控件、正式 Action、业务状态、输出文件还是视觉效果。菜单/键盘/拖拽需求必须经过相应真实输入；直接 Action 可以验证业务入口，但不能声称覆盖了文件选择或 UI 输入。

## 先查已有场景和工具

新增或迁移跨平台 Journal 场景遵循 [跨平台场景迁移](../../../docs/acceptance.md#跨平台场景迁移)。
共用源 Journal 统一通过正式验收入口解析基准，平台差异须经对应平台真实回放验证。

查最接近场景的 Journal、metadata、输入资产、预期来源和当前页面/Action；不能只复制旧坐标、DB ID、延迟或截图路径。确定本次需要触发什么、观察什么，以及哪些现有断言已能覆盖。
优先使用可复用的受控模型、独立参考和现有 JSON/runner/session/repository。增加普通场景只写声明式场景与必要资产，不为每个用例创建专属 Python 执行器、私有 RPC 或另一套报告。
活动回放必须统一登记为 `scenarios/<id>/events/Journal.gpjournal`；禁止在 `replay/` 等嵌套目录留下第二套入口。使用共享 `discover_scenarios()` 检查整库，不以扫描出的数量代替完整性检查；未登记 Journal 必须阻断回归。
场景 metadata v3 只选择 DB 验收（db）或标准截图验收（screenshot），并用 acceptanceTarget 写清目标，遵循 docs/verification-methods.md。每个截图步骤都必须绑定标准并在后台按原尺寸整图逐像素比较，比较完整 RGBA（包括 FPS 区域，无排除），数据场景也不例外；未完成为 pending，缺标准或不一致不能通过。先补标准 DB/标准截图并核对，再用共享执行器重放。每个场景不单独配置验证脚本，不扩展宽泛的规则体系。
已有协议能表达时直接使用；确需新观测能力时先检查现有业务/测试入口，再区分应补原生检查还是扩展正式协议。新 kind/字段必须有明确需求、实现和验证，不在场景里先编一个工具不支持的入口。

## 构造和执行

1. 优先复用或调整已有最小场景；新行为才增加相应场景。JSON、资源与 sidecar 按 [协议与证据](references/protocol-and-evidence.md) 组织，保留仍有独立覆盖价值的旧用例。
2. 从真实 `objectName`、窗口与当前布局确认输入定位，发送标准 Qt 输入事件；不调用 QML 方法或注入业务状态。
3. 定义独立预期：DB 序列化、允许的截图基线或任务所需的几何/输出检查。当前错误输出不能未经确认成为通过基线。
4. 使用 `journal_runner.py` 或 GUI 共同使用的 `JournalExecutionSession`，新建结果目录，保留输入哈希、启动日志、执行结果与报告。
5. 检查执行、业务异步终态、验收断言和清理结果；需要独立检查的产物另外核对并标明范围。

## 完整业务流程验收

用户要求“每项都测”或“按流程全部跑一遍”时，先按当前菜单、模式和业务分支列出覆盖矩阵，再逐项运行对应 JSON。覆盖所需的参数输入、生成、预览、文件选择器导出、结果采纳及后续操作；源码审核、原生 CTest 和离屏控件测试分别提供证据，不能代替真实应用流程。校准任务另读 [校准流程与证据](references/calibration-workflows.md)，复用已入库场景。

每项结果应能追溯到实际执行的 JSON 路径/哈希、运行目录、正式 acceptance 和对应业务产物。按任务独立核对记录或文件，保留正式报告原值；没有内置断言时仍报告 `not_verified`，并明确哪些检查另行完成。只保存 JSON、截图或测试清单不等于已经执行和验收。

出现失败时，在已授权范围内继续定位环境、输入、预期或生产实现，必要时修正并定点复跑；保留失败证据和复跑结果。可继续调查的问题不能仅记为“已知失败”就结束验收；真正无法继续时说明具体阻碍和未完成项，不扩大通过结论。

## 正式 CLI 示例

在 App 根目录，先将占位路径换成核实后的实际绝对或相对路径：

```sh
python3 tools/run_acceptance.py \
  --cases <scenario-id> \
  --application <executable> \
  --output <new-result-directory>
```

`--application` 接受可执行文件路径。需要导出产物的场景还须提供 `--exports`。诊断录制文件或运行时
Journal 可直接使用 `python3 tools/journal/journal_runner.py --run <Journal> --app <executable> --output <new-result-directory> --background`，由共享 Session 启动独立的本地回放实例。

## 解释结果

- `acceptance=passed`：执行成功且全部 DB／截图比较通过；截图 Action 也必须比较独立标准。
- `acceptance=needs_review`：执行及清理完成，实际比较差异或额外尾信号待复查；计入执行通过，严格验收仍未通过。正式队列最多串行复查两轮，保留每轮证据。
- `acceptance=pending`：后台图片比较未完成，不能算通过。
- `acceptance=not_verified`：执行完成但没有有效比较，或仅采集候选；不是自动验收通过。
- `acceptance=failed`：输入、必需信号、取数、通信或清理等执行硬失败，保留错误。

截图动作成功只证明文件生成；原生业务日志、DB、文件或独立几何检查各自支持相应结论。报告实际覆盖与剩余未验证范围，不用测试清单存在或 CLI 成功代替验收。
完成前核对场景是否经过所需真实入口、断言是否独立有效，以及是否为测试额外改变了产品行为、共享资产或无关执行器。失败时先定位协议、环境、预期或产品问题；涉及修复则应用 `geoplatform-bugfix`，不靠放宽断言获得通过。
