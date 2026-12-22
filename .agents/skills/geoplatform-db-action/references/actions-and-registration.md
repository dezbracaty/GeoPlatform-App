# Action、Handler 与注册

路径相对 `APP_ROOT`。

## 执行与完成

入口是 `src/Base/BaseInteraction/src/ActionManager.cpp` 的 `triggerActionInternal()`，配套 `ActionContext.hpp`、`IActionHandlerBase.hpp` 和 `ActionHandlerRegistry`。先检查 admission、当前 environment、HandlerType、参数和既有 active handler。
`src/Interaction/include/StandardActionHandler.hpp` 默认是 Exclusive，提供 `activate(context)` 和 `onExit()` 的上下文管理。具体 Handler 的 `onEnter()` 和 AI 入口返回 `ActionState`，由每条业务路径声明完成时机和激活状态：

- `FinishedAndExit`：业务操作已经结束，ActionManager 调用一次 `onExit()` 并释放路由层。
- `FinishedAndKeepActive`：本次操作已经结束，Handler 继续接收交互输入或后续 Action。
- `Pending`：实际业务尚在运行或等待用户，使用 `reportInvocationState()` 报告状态，并在真实结束点调用 `completeInvocation(context, CompletionDisposition::Exit/KeepActive, result)`。

Background、Middleware 和 Exclusive 的路由规则独立于 invocation 终态。常驻输入 Handler 可以连续完成多个 Action，实际退出时才调用 `onExit()`。有限导入、导出任务使用 Exclusive 的挂起和恢复协议；后台工作完成后发布结果并明确退出。异步回调使用当次 `ActionContext`，共享缓存实例的后续激活不受旧回调清理影响。委托导入通过 `invokeTrackedAction()` 传递父上下文与退出决策，子业务终态沿该关系传回父 invocation。
结果包含 `accepted/success/pending/result/error/error_code/invocationId/status` 等字段。UI、AI 与 Journal 使用实际 invocation 状态，AI descriptor 的 `async` 属性提供能力说明。终态由 ActionManager 统一发布，`actionCompleted` 使用 Action ID 和业务成功状态，异步调用还通过 `invocationCompleted` 交付最终回执。Journal 通过 `ActionContext::reportCompletion()` 记录一次真实终态。
标准 Esc 仅对活跃 Exclusive 工具默认请求退出，后台/中间件不应因此吞掉 Esc。修改取消行为需核对工具自身 onExit、任务取消、资源释放和重新进入。

## 正常入口与 AI 契约

普通 UI 可通过 `ActionManager.triggerAction(code, params)` 或已存在的 Bridge/服务接口执行。新增能力复用最接近的生产入口。
先列清本次所需参数、选择来源、输出、错误和完成时机，再检查已有 action 是否可直接调用或以有限参数扩展。不要为同一业务行为按菜单、快捷键、AI 或 Journal 分别复制执行算法；确需不同交互准备时让入口复用底层业务操作，而不强行合并无关状态机。
用户要求 AI 可调用时，再检查 `getAIDescriptor()`、`AIDescriptorHelper.hpp`、`onEnterForAI()` 及参数 schema。写操作 descriptor 需要结构化契约；声明的动作必须由真实 Handler 实现，并设置正确的 error/result。
不要为了 UI 功能默认开放所有动作给 AI，也不要将 descriptor 元数据当作实际权限或实现。
`UndoRedoHandler.cpp` 展示普通入口与 AI 入口范围可能不同，验证时分别说明。

## 模块注册

- `src/Interaction/include/InteractionRegistration.hpp`：`REGISTER_INTERACTION_ACTION`、persistent 与 QML singleton 宏。
- `src/Bridge/include/BridgeRegistration.hpp`：Bridge 的 QML type 和 custom singleton 注册宏。
- 模块的 `*Registration.cpp`：拥有自己的 ModuleRegistrationList 和 `registerModule()`。
- `cmake/ApplicationModuleComposition.cmake`：消费全局模块列表，生成 Application 调用文件。
- `src/Application/src/main.cpp`：先执行模块注册，再加载正式 QML。

新增类沿所属模块的注册机制登记；检查该翻译单元进入构建及静态链接保留。模块不反向包含 Application 注册头，不在 main.cpp 再维护一份具体类清单。
若新增完整模块，再核对 Foundation 提供的 `geoplatform_register_module()` 和现有 CMake 用法；独立 App 中 Foundation 来自 SDK/应用组合。
快捷键要在动作注册完成后解析，新增菜单、快捷键或启动动作需核对当前注册/启动顺序。
已经存在的模块列表、注册宏和启动组合能够承载需求时直接使用，不另设手工类清单、第二个注册容器或隐藏启动扫描。新增 API 或注册项需有真实调用者，避免预留未使用的入口。

## 验证

根据修改选择启动 admission、模块注册、键盘快捷键、environment 路由和 Handler 生命周期检查。独立 App 的 `StartupAdmissionCheck` 在 `CMakeLists.txt` 中由 `GEOPLATFORM_BUILD_SDK_CHECKS` 启用；更多检查只在完整宿主可用。
若用户要求菜单、快捷键或拖拽，验收必须包含对应输入；直接调用 Handler 只能验证业务执行部分。
