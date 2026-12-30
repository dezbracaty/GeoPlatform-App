# GeoPlatform-App

GeoPlatform 应用开发仓库，使用 CMake 编译上层源码并链接预编译的 [GeoPlatform-SDK](https://github.com/dezbracaty/GeoPlatform-SDK)。
开发应用只需本仓库、所选平台 SDK 和 Orca 子模块，无需完整源码主仓库。

## 可开发的源码

| 目录 | 职责 |
| --- | --- |
| `src/Base/` | BaseDB、BaseGeometry、BaseUI、BaseInteraction |
| `src/AppDB/` | 应用 DB 类型，可按业务需求新增和扩展 |
| `src/Document/` | 文档与对象管理 |
| `src/` 中其他模块 | 应用组合、交互、切片、打印机、服务等业务功能 |
| `qml/`、`resources/` | 页面、组件及应用资源 |
| `ThirdParty/OrcaSlicer/` | 保留源码交付的切片依赖 |
| `cmake/GeoPlatformThirdParty.cmake`、`cmake/thirdparty/` | 共用的第三方依赖入口与原有 fetch 规则 |

底层事务实现、通用渲染基类、线程、Session、帧交换和原生资源管理由 SDK 提供。
`src/Rendering/` 提供 VTK/Filament 的具体 DBSync、业务注册和模型材质规则。宿主和独立 App 均从 `src/Rendering/Backends/` 编译 VTK 与 Filament provider 及原生扩展。VTK 是 App 的必需依赖，Filament 可通过 `GEOPLATFORM_ENABLE_FILAMENT` 选择。SDK 提供通用渲染接口、帧调度、Qt 呈现与公共资源。
新增业务 DB 的绘制支持或修改具体 DBSync，只需修改并编译 App；SDK 通过公开的基类及工厂声明支持继承和注册。
修改 SDK 基类布局、虚函数表或运行机制时，仍需重新生产配套 SDK。BaseRender 与界面继续使用后端无关的 Session/帧/拾取契约。

## 获取代码与 SDK

先安装 Git LFS，然后执行：

```bash
git lfs install
git clone --recurse-submodules https://github.com/dezbracaty/GeoPlatform-App.git
cd GeoPlatform-App
git clone --branch windows https://github.com/dezbracaty/GeoPlatform-SDK.git ../GeoPlatform-SDK
git -C ../GeoPlatform-SDK lfs pull
```

上例 Windows 使用默认 SDK 分支 `windows`，Mac 默认使用 `macos`。正式候选应先检出所选平台的完整 SDK SHA，再执行 LFS pull；不要在同一轮构建中重新解析前进中的分支。
SDK checkout 内按 `<架构>/<构建类型>/` 分槽，文件包则按 `SDK/<架构>/<构建类型>/` 分槽。App 不再维护 SDK gitlink，也不自动回退旧 SDK。配置时必须显式提供 `GEOPLATFORM_SDK_ROOT`；该路径指向 checkout 根或导出包的 SDK 目录。
SDK 格式 3 提供内部库与 UI 二进制/同源 QML 资源；SmoothUI、SmoothUIDock 及其 KD 依赖不需要私有源码 checkout。
独立 App 消费时校验 SDK 的完整文件清单、摘要和 UI 包合同。当前 App 与 Orca 源码可独立选择，无需与 SDK 的生产提交或内容摘要相同。

## CMake 编译

请使用与 SDK 二进制兼容的 C++ 工具链及 Qt；实际生产环境记录在所选 `<架构>/<构建类型>/sdk-build.json`。当前独立 App 要求 Qt 版本完全匹配；Windows 的 MSVC 主次版本及运行库也必须与 SDK 匹配。
Windows 使用 MSVC 开发环境，macOS 最低版本为 15。
安装 CMake 3.25+、Ninja、配套 Qt（含 Quick、QuickControls2、Quick3D、Network、Concurrent、Multimedia 等模块），
将 Ninja 等构建工具加入 PATH。从本仓库根目录按目标架构和配置选择同名 configure、build 或 workflow 预设。

| 平台及目标架构 | Release 预设及目录 | Debug 预设及目录 |
| --- | --- | --- |
| macOS arm64 | `release-arm64` · `build-arm64-Release/` | `debug-arm64` · `build-arm64-Debug/` |
| macOS x86_64 | `release-x86_64` · `build-x86_64-Release/` | `debug-x86_64` · `build-x86_64-Debug/` |
| macOS Universal | `release-universal` · `build-universal-Release/` | — |
| Windows / Linux | `release` · `build-Release/` | `debug` · `build-Debug/` |

以下命令以 macOS arm64 为例。

```bash
export GEOPLATFORM_SDK_ROOT=/absolute/path/to/GeoPlatform-SDK
cmake --workflow --preset release-arm64
```

双架构 App 使用 `cmake --workflow --preset release-universal`。所选 SDK 根应包含 `arm64/Release` 和 `x86_64/Release` 两槽。成品为 `build-universal-Release/GeoPlatform.app`。

也可传入固定完整 `SDK_REF`、可选 `APP_REF`，由 App 通过 Git/LFS 初始化实际选定源码和 SDK。未设置 `GEOPLATFORM_CI_SOURCE_ROOT` 时，选定检出放在控制 App 的 `build-selected/{App,SDK}`，同一候选的 Release 和 Installer 可复用实际编译树。

VS Code 用户用文件资源管理器将 [vscode-template](vscode-template) 整个目录复制为本仓库的 `.vscode`，安装推荐的 CMake Tools、C++ 扩展，在 `settings.json` 中填写：

- `cmake.cmakePath`：本机 CMake 可执行文件路径；已在 VS Code 的 PATH 中时可保留 `cmake`。Windows 使用 VS 自带 `cmake.exe`。
- `cmake.configureEnvironment.Qt6_DIR`：包含本机所选 `Qt6Config.cmake` 的目录。

独立 App 在本机 `.vscode/settings.json` 的 `cmake.configureSettings` 中填写所选 SDK checkout 或导出包 SDK 目录的绝对路径。

```json
{
    "cmake.configureSettings": {
        "GEOPLATFORM_SDK_ROOT": "/absolute/path/to/SDK"
    }
}
```

模板显式显示底部 CMake 状态栏。在状态栏或 CMake 项目面板选择配置预设和同名构建预设，点击 Configure，再点击 Build；也可使用默认构建快捷键。
预设与输出目录对应关系见上表。macOS 在 CMake Tools 中选择带目标架构的 configure 和 build 预设。

整个 `.vscode/` 和 `CMakeUserPresets.json` 均为本机文件，默认忽略。已有个人设置时按模板补充，不覆盖原有内容。

Qt 路径占位符必须替换。若 Ninja 或 Python 不在 VS Code 的 PATH 中，可在
`cmake.configureEnvironment` 中补充 `CMAKE_MAKE_PROGRAM`（Ninja 可执行文件完整路径）和
`Python3_EXECUTABLE`（Python 3 可执行文件完整路径），不需要在终端导出环境。
Windows 的 MSVC 开发环境由 CMake Tools 加载；macOS 使用系统选中的 Xcode。
独立 App 必须有对应架构及配置的 SDK 包，尤其 Debug 不能使用 Release SDK；缺少时 CMake 会列出可用包。
Apple Silicon 上的 Intel 第三方宿主工具及 Intel App 可能需要 Rosetta。
在 App 根设置 SDK 和 Qt，再选择固定安装包：

```sh
cmake --workflow --preset installer          # Universal
cmake --workflow --preset installer-arm64
cmake --workflow --preset installer-x86_64
```

Installer 用 `release-<架构>` 在 `build-<架构>-Release/` 中构建对应的 `GeoPlatform`。Universal 合并两个薄构建，在 `build-installer/GeoPlatform.dmg` 输出成品，并要求同一 SDK 根下的两个 Release 槽。薄 DMG 位于对应 Release 树的 `installer-stage/GeoPlatform.dmg`。签名为本地 ad-hoc。

Installer 配置优先解析 `SDK_REF`。使用文件包时，显式 `-DGEOPLATFORM_SDK_ROOT=...` 优先于本次环境路径，本次环境路径优先于 Installer 缓存。没有新输入时沿用该任务保存的文件路径。通过 `SDK_REF` 选中的 checkout 不写入文件路径缓存。

命令行用户在已配置 MSVC 开发环境的 PowerShell 中显式选择本机安装路径和 Qt：

```powershell
$CMakePath = 'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$env:Qt6_DIR = 'C:/path/to/Qt/msvc2022_64/lib/cmake/Qt6'
$env:GEOPLATFORM_SDK_ROOT = 'C:/path/to/GeoPlatform-SDK'
& $CMakePath --workflow --preset release
```

`CMakePath` 是终端变量，用来选择启动工具；不是项目要求新增的 CMake 配置变量。VS Code 的 `cmake.cmakePath` 不影响终端中的裸 `cmake` 命令。
上面的通用命令和下面的更新、扩展检查命令在 Windows 下也应使用所选 VS CMake 执行。

CMake 会编译本仓库的 Base、AppDB、Document 和业务源码，并链接 SDK 中的库。
SDK 格式 3 提供内部库（含 Tr、TransDB、JournalSystem）、SmoothUI/SmoothUIDock/KDDockWidgets 二进制闭包及配套公开声明、同源 QML 资源；其他公开第三方仍由原 fetch provider 提供。
App 检查 SDK 的平台、格式、编译器及 MSVC 工具链和运行库，根据 SDK 元数据校验依赖版本与开关，查找匹配的 Qt，再用与根项目相同的 fetch 规则准备第三方目标，最后导入内部 SDK。
本分支需要渲染 ABI 2。App 在 GUI 线程向 `RenderView::bindSource(context, factory)` 传入已选择的 `ViewportFactory`，具体后端在 App 内接收文档只读视图和拾取策略。
VTK、OCCT、RTTR、Embree、spdlog 等从原有机器级缓存使用配套安装的库和头文件；兼容缓存可复用，缺失时由原有规则下载或构建。Eigen/cereal 是头文件库。App 通过既有规则获取 VTK 的库和头文件，以及启用 Filament 时所需的工具与引擎归档。独立 App 使用配套的 SDK 槽。

外部 provider 可通过 `GEOPLATFORM_APP_RENDERER_BACKEND_SOURCE_DIRS` 以分号分隔声明 App 源码目录。显式列表必须包含 `src/Rendering/Backends/Vtk` 的实际路径，可加入已启用的 Filament 和其他 App provider。App 先调用 SDK 导出的工厂，再按 App 列表顺序调用工厂。宿主的 `GEOPLATFORM_RENDERER_BACKEND_SOURCE_DIRS` 用于引擎无关的 SDK provider。旧自定义列表中的内置 VTK 或 Filament 改用 App 路径，原来排在这些内置项后面的 provider 一并迁到 App 列表以保留顺序。
只使用 SDK 通用接口的 provider 使用默认 `NEUTRAL` 类别和 `RendererBackendCatalog&` 注册签名。使用 App 文档的 provider 在 App 列表中声明 `CATEGORY APP_DOCUMENT`，通过 `AppRendererBackend.hpp` 的 `RegisterAppRendererBackend` 注册。
SmoothUI、SmoothUIDock/KDDockWidgets 由 SDK 提供；miniz 仍从 Orca 子模块源码编译，libslicer 使用原有独立构建缓存。其缓存键含源码绝对路径，因此不同 checkout 首次可能重新编译 libslicer，不迁移缓存或复用含其他源码路径的构建树。
不混用旧完整 SDK 格式或不同平台/配置的头文件；没有配套格式 3 的平台槽会明确报缺失，需要根项目在相应平台生产。
不提供单独的环境检查入口；preset 和共享 fetch 入口不额外限制并发数。OrcaSlicer 自身依赖脚本保留其已有构建行为。
Windows 必须提供有效的 `Qt6_DIR`；缺失或目录不含 `Qt6Config.cmake` 时，在 `project()` 前报错停止。
可通过环境变量、`-DQt6_DIR=...` 或本地 CMake 配置提供，已有合法缓存也算已提供；显式 CMake 值优先于环境默认值。
Windows 只查找所选 Qt 目录，不自动改用其他安装。macOS/Linux 保留标准 Qt6_DIR、prefix 和 Kit 查找方式。
Qt 组件查找失败时会停止配置，保留原始诊断，并提示标准路径配置示例；其他 SDK 依赖错误不会被当作 Qt 配置错误。
不在仓库中固定安装路径。Qt 版本须与 SDK 匹配；更换 Qt 或依赖 ABI 时重建配套 SDK，并使用新的项目构建目录。
普通产品配置的环境默认值不会覆盖旧缓存。Installer 的 SDK 路径按上述规则重新选择。纯 build 未触发重新 configure 时不会执行这些输入检查。
SDK 导出器只生成 SDK 文件包，不复制 App 源码或内嵌 SDK 到 App。独立 App 源码与 Orca 输入另行准备，配置时始终显式指定外置 SDK_ROOT。Git checkout 根据实际受管源码校验输入；非 Git 源码文件包须携带完整 ThirdParty/source-inputs.json 并通过相同内容摘要检查，不能伪造 Git 元数据或来源。
SDK 动态库会自动复制到应用包中。Qt 开发环境由本机提供；Windows 安装包通过下面的目标完成 Qt 部署，应用签名由发布者处理。
libslicer 运行库和预设资源由现有部署任务跟踪；增量更新运行库时，即使主程序不重新链接，也会复制到运行目录。
Debug 预设需要同一个 `GEOPLATFORM_SDK_ROOT` 下对应架构的 `Debug/` SDK 槽。

## macOS OpenGL 显示同步

macOS OpenGL 主窗口默认使用 Qt DisplayLink 调度，原生交换间隔为 0（Qt/原生为 1/0）。
在「设置 → 渲染」开启「兼容显示同步」，重启应用后恢复原生垂直同步（1/1）。关闭此项并重启可回到 1/0。

显式 `GEOPLATFORM_MACOS_GL_SWAP_INTERVAL_ZERO=0` 使用 1/1，`=1` 使用 1/0，两者都优先于保存的偏好。
显式 `GEOPLATFORM_DISABLE_VSYNC=1` 优先使用全局 0/0。退出已有实例后可用下列命令启动。

```sh
open -n /path/to/GeoPlatform.app
open -n --env GEOPLATFORM_MACOS_GL_SWAP_INTERVAL_ZERO=0 /path/to/GeoPlatform.app
```

## Windows 安装包

安装 Inno Setup 7 并提供 Qt 和 SDK 后，在 App 根目录执行：

```powershell
& $CMakePath --workflow --preset installer
```

该入口先复用实际 x64 Release 编译，再在该构建树重新生成 `installer-stage/dist/`，部署 Qt、依赖 DLL 和切片资源，再编译 `installer-stage/package/InstallerScript.iss`。
安装包位于 `build-Release/installer-stage/package/GeoPlatform-<版本号>-<YYYYMMDD>.exe`，日期取打包当天。安装时按需安装内置的 VC++ x64 运行时。
CMake 从 PATH 和 Inno Setup 7 的标准用户/系统安装位置查找 ISCC。
非标准位置可先在 `cmake --preset installer` 时指定 `-DISCC_EXECUTABLE="<安装目录>/ISCC.exe"`。
缺少 ISCC 只会让安装包目标报错，普通 configure 和编译仍可使用；安装工具后重新 configure。
此目标仅用于 Windows Release，不自动安装工具、运行安装器或发布产物。

安装向导提供两种互斥的安装方式：

- **重置 GeoPlatform 默认选项和切片选择**：更新程序，用包内 `GeoPlatform.defaults.ini` 替换启动安装器用户的 `%LOCALAPPDATA%\GeoPlatform\GeoPlatform.ini`，并清除切片选择记忆。默认中文、最小化导航窗格，用户另存的预设、模型和项目文件保留。
- **保留现有 GeoPlatform 设置**：只更新程序，用户 INI 原文件保持不变。

检测到用户 INI 或切片选择记忆时默认选择覆盖安装，否则默认选择全新安装；不会记住上次的重置选择。需要静默安装时，可用 Inno Setup 标准参数 `/TASKS="settingskeep"` 或 `/TASKS="settingsreset"` 明确选择，未指定则使用相同的自动选择规则。
默认 INI 由仓库 `config/GeoPlatform.defaults.ini` 维护，路径项留空后由程序采用当前用户的默认目录，不复制打包机器的个人配置。
配置检测和替换在安装器原始启动用户身份下执行，UAC 使用另一个管理员账户授权时也不会改写该管理员的配置。请正常双击安装器，再按 UAC 提示授权；预先以其他账户启动安装器时，该账户本身就是安装器的启动用户。
安装目录和关联由 GeoPlatform 安装器独立管理。后续升级通过现有应用关闭流程退出运行中的 GeoPlatform，完成后可从最后一页启动。配置操作仅发生在安装阶段。

## 系统文件关联与网页打开

Windows、macOS 和 Linux 的主窗口默认以 1440×960 Qt 逻辑像素启动，小屏幕会按可用工作区缩小。
启动新进程时可传入 `--window-size 1382x954` 指定主窗口客户区。自绘 AppBar 包含在客户区内，
系统外框占用额外的工作区，启动页保持自己的尺寸。指定的客户区放不下时，程序报告所需尺寸与实际工作区并退出。
该参数决定初始尺寸，之后可正常拖动、缩放或最大化。

命令行尺寸可以与文件参数一起提供。已有单实例接收文件和激活请求，尺寸留给新启动的主窗口。
内建重启保留尺寸参数，重新打开文件仍需提供文件路径。通过桌面打开 Journal 的常规路径使用默认主窗口尺寸。

应用支持从系统打开 STL、3MF、G-code 和 `.gpjournal`。STL 沿现有单位确认导入，3MF 保留项目/模型选择及替换确认，G-code 打开预览。冷启动以 `.gpjournal` 为首个打开请求时，应用就绪后在同一窗口回放。已有实例接收文件时沿用独立回放窗口。回放完成后保留结果窗口，报告保存在当前用户的 GeoPlatform 应用数据目录下的 `Journal/playbacks/`。
桌面 `.gpjournal` 由 GeoPlatform 内置的 C++ Journal 执行器回放。回放读取当前配置根中的切片配置，热打开的专用窗口使用配置副本，该窗口内的切片预设修改随会话结束清除。开发用的 Journal 工具由 Python 启动，测试实例在未指定配置根时使用隔离预设。

`GEOPLATFORM_CONFIG_ROOT` 指定应用的配置根，其中包含 `GeoPlatform.ini`、`render.ini`、`keyboard_shortcuts.json` 和 `slicing/`。macOS 默认使用 `~/Library/Application Support/GeoPlatform/`，Windows 默认使用 `%LOCALAPPDATA%\GeoPlatform\`，Linux 默认使用 `$XDG_CONFIG_HOME/GeoPlatform/`（或 `~/.config/GeoPlatform/`）。设定独立配置根时应用从该根读取和保存设置。
GeoPlatform 首次启动采用自身默认设置。旧版 INI、快捷键和用户预设留在原目录。
Windows 安装器、macOS App 的文档声明及 Linux 包的 desktop/MIME 配置提供打开方式；不覆盖用户已有的文件默认应用。
需要默认双击打开时，在系统的“打开方式/默认应用”中选择 GeoPlatform。macOS 使用完整部署的 App，先正常打开一次使系统识别其处理能力。

在 Journal 网页工作台的“录制”中打开已有录制，选择“导出 .gpjournal”。导出保留原录制的 JSON、格式版本和相对路径。包含相对引用时，将导出的文件与原 `events/Journal.gpjournal` 放在同一目录，或在目标位置保留同样的资源布局。

命令行也可传入一个或多个文件，含空格的路径需要引号。普通启动会将请求转交同用户、同一可执行文件路径的已有实例；不同安装/构建路径彼此隔离。
文件按序处理，最多接纳 32 个未完成项。某项失败或用户取消后继续其余项；启动失败、退出或队列已满会明确拒绝请求。
转交回执仅表示已接纳到内存队列，不代表导入成功或崩溃后的持久化保证。文件/链接参数不会在设置页重启时再次导入。
带显式 Journal 专用参数（例如 `--ghost-port`、`--journal-replay-id`）的进程保持独立。macOS 将本地 `.gpjournal` 交给专用进程时，专用进程把文件转交普通打开入口。

网页可以通过自有协议唤起浏览器所在电脑的应用：

```javascript
const link = 'geoplatform://open?file=' + encodeURIComponent(httpsDownloadUrl);
```

仅接受 HTTPS 模型地址；下载地址没有文件扩展名时，追加 `&name=` 与经过 `encodeURIComponent` 编码的纯文件名，例如 `model.stl`。
文件名限 STL、3MF、G-code，不能包含目录；地址明确为其他格式或与文件名格式冲突时拒绝。
应用显示当前外部下载的进度和取消按钮，完整下载后复用正常导入流程；下载或导入失败会提示。
协议不能执行任意 Action、脚本或打开任意本地路径，也不复用 Journal 控制端口。
在电脑 B 点击链接会打开 B 上的应用；控制电脑 A 的录制/回放仍使用连接 A 的 Journal 网页工作台。

## 更新代码

Mac CI 的 SDK Update、Installer 和 Regression 共用 Runner 服务配置的
`GEOPLATFORM_CI_SOURCE_ROOT=S` 与 `GEOPLATFORM_MACHINE_BUILD_LOCK`。
唯一产品源码为 `S`（宿主）和 `S/App`，SDK 消费检出固定为 `S/SDK`；
宿主通过本地 `.git/info/exclude` 的 `/SDK/` 精确排除此生成目录。
workflow 控制代码检出到 Runner `_work` 内专用子目录，与 `S` 分离，
不能把 checkout 放在可清空共享源码的工作根。SDK 开始前只允许干净 App 的提交切换，
先恢复宿主 App gitlink，再校验全部来源；真实修改与未跟踪源码均拒绝。

Build Installer 和 Run Regression 的手动派发默认使用 `platform=windows`、`runner=auto`。
`auto` 按平台选择 Windows 115 或共享 Mac，也可以显式选择 `windows-115` 或 `macos-shared`。
平台与机器不匹配时，工作流报错。两平台的 Run Regression 都通过
`cmake --workflow --preset regression` 执行全量 Journal，并按所选 TestAssets 核对场景计划和结果。
定点回放可通过 Journal 网页工作台和 `tools/run_acceptance.py` 发起。

以下终端示例为 Windows/Linux；macOS 将 `release` 替换为对应架构的预设。
在 VS Code 中也可通过 Git 界面更新，再对当前预设执行 Configure/Build。

```bash
git pull --ff-only
git submodule update --init --recursive
git -C ../GeoPlatform-SDK fetch origin
# 先在独立 SDK checkout 检出本次选定的完整 SHA，再执行：
git -C ../GeoPlatform-SDK lfs pull
cmake --preset release -DGEOPLATFORM_SDK_ROOT=../GeoPlatform-SDK
cmake --build --preset release
```

Orca 使用 App 记录的子模块指针。SDK 独立选择准确提交，不使用旧 SDK 子模块指针；缺失时检查显式 SDK_ROOT、架构及构建类型。提示 LFS 指针时在所选 SDK checkout 执行 `git lfs pull`。

## 可选扩展检查

下面以 Windows/Linux 为例；macOS 的预设和构建目录按上面的矩阵替换。

```bash
cmake --preset release -DGEOPLATFORM_SDK_ROOT=../GeoPlatform-SDK -DGEOPLATFORM_BUILD_SDK_CHECKS=ON
cmake --build --preset release --target SDKConsumerExtensionCheck
ctest --test-dir build-Release -R '^SDKConsumerExtensionCheck$' --output-on-failure
```

该检查验证应用侧自定义 DB 的注册、文档使用及渲染器工厂注册，不覆盖自定义 DB 的实际绘制。

## 脚本与验收工具

`CMakePresets.json` 定义构建预设，`scripts/` 包含 CMake 使用的部署实现和独立的诊断工具。
从仓库根目录运行 `cmake --preset <preset>` 和 `cmake --build --preset <preset>`。SDK 的原生导出由完整宿主负责。
macOS 双架构实现为 `scripts/build_macos_universal.py`，默认目录与 preset 一致；
普通 `GeoPlatform_dist` 调用 `scripts/deploy_macos.py`，两者共用 `scripts/macos_bundle.py` 的部署清理和依赖审计。
Release 薄架构配置完成后，可在所选构建目录构建 `GeoPlatform_dist`，输出位于本仓库 `dist/`。
该目标先构建应用，再部署、临时签名、检查依赖并生成 DMG；正式发布还需要签名和公证。

截图必须通过 `scripts/auto_screenshot.sh --app /path/to/GeoPlatform.app` 指定本次构建的产物。
崩溃分析使用 `scripts/analyze_crash.sh`，通过 PATH、`MINIDUMP_STACKWALK` 或 `--stackwalk` 选择工具，
可用 `--symbols` 指定符号目录；工具失败会原样返回失败码。

配置匹配的 Qt 与 SDK 后，在 macOS 或 Windows MSVC 开发终端从 App 根目录运行本地全量回归。`build-regression/` 已配置 SDK 时沿用其缓存值，首次配置可通过环境变量选定 SDK。下例使用 PowerShell，macOS 可用 `export GEOPLATFORM_SDK_ROOT=/path/to/selected/SDK`。

```powershell
$env:GEOPLATFORM_SDK_ROOT = 'C:/path/to/selected/SDK'
cmake --workflow --preset regression
```

回归预设构建 Release App 和原生测试，运行 CTest，再启动本机 Journal Server 并回放全部场景。单个用例失败后继续，最后汇总两个阶段的结果。终端输出 Server 地址和连接码，场景报告位于 `output/regression/`。CTest 在执行相关测试前只读检查已就绪的 `tests/TestAssets` 并显示路径和 SHA，缺失时明确失败。设置环境变量 `GEOPLATFORM_TEST_ASSETS_SHA` 仅校验已有目录的完整提交，不授权下载。普通构建和安装包不要求该目录。

在完整宿主根目录可单独运行基础 CTest。Windows 在匹配的 x64 MSVC 开发终端使用 Visual Studio 自带的 CMake 和 CTest，`Qt6_DIR` 指向配套 Qt。Journal 使用 `tools/requirements.txt` 中的 Python 依赖，真实窗口与渲染检查需要可用的桌面和 OpenGL。

```powershell
cmake --preset release -DQt6_DIR="$env:Qt6_DIR" -DGEOPLATFORM_BUILD_TESTS=ON
cmake --build --preset release --target geoplatform_build geoplatform_basic_checks
ctest --test-dir build-Release -L '^geoplatform-basic$' --output-on-failure --no-tests=error
```

macOS 和 Linux 也在原生 `release` 的 `build-Release` 中运行相应宿主 CTest。可用后端决定注册哪些渲染检查。

宿主的 `Core/tests/CoreCheck.cpp` 覆盖通用几何、事务和后端帧契约。App 的 `AppCheck.cpp` 覆盖启动、文件入口、模型关系与历史、预设、切片和导出。`DesktopCheck.cpp` 覆盖共享 UI、产品主题和盘面渲染。Journal 测试从 CTest 的原生测试及正式场景入口执行。所需测试数据由测试生成，预设由正式构建部署。

App 专项测试由 `tests/specialized/CMakeLists.txt` 注册，可用相同正式 preset 构建 `geoplatform_app_specialized_checks` 目标。宿主完整回归从根构建目录编排 App、架构和依赖 CTest。依赖资产的专项与完整回归使用下方的 TestAssets 准备入口。

macOS 的 `build-regression/` 是回归调度目录。它用本机架构的 `release-<架构>` 启用测试，CTest 结果写入 `build-<架构>-Release/Testing/`。同一 Release 树中的普通构建、安装包和回归顺序执行。Windows 在 `build-regression/` 中构建和测试。

从 App 根目录显式准备资产：

```sh
cmake -DTEST_ASSETS_REF='<branch-or-full-sha>' -P cmake/thirdparty/fetch_test_assets.cmake
```

只有明确传入 `TEST_ASSETS_REF` 才准备或更新资产。未传 ref 时只读预检。CMake 使用本机 Git 凭据，拒绝更新脏工作区或未知目录，并输出实际路径和 SHA。回归工作流的 `test_assets_ref` 默认为 `main`，可指定其他分支或完整 SHA，固定结果沿 `GEOPLATFORM_TEST_ASSETS_SHA` 传入回归。验收使用包含当前 Journal 对象名和场景基准的资产提交。TestAssets 预检通过且默认全量实际发现零个活动场景时，Journal 记录 `skipped`，计划和执行均为 0，正式回归返回失败。资产缺失或无效时回归失败，显式选例用于诊断，正式全量回归仍返回失败。
共享执行业务验收的是 `tools/run_acceptance.py`。从 App 根目录运行 `bash tools/journal/run_gui.sh` 启动网页工作台，即使场景库为空也可录制和查看已有结果。执行与文件保留在服务电脑。
`--journal-tools` 保留为显式开发覆盖；正常测试无需配置外部目录。
目录、输入契约、统一报告和通过规则见 [应用验收架构](docs/acceptance.md)；
默认业务场景的操作和检查点见 [Journal 业务回归场景](docs/regression-scenarios.md)。

Zed 用户可将 `zed-template/` 复制为本地 `.zed/`。Configure 和 Build 任务直接运行 CMake。
将两个任务中的预设占位符设为上表中同一个目标预设，在编辑器环境提供 `Qt6_DIR`，并在 Configure 中填写所选 SDK 目录。
`.zed/` 与 `.vscode/` 一样默认忽略；复制模板前保留原有个人设置。

## 模型文件导出与工程保存

普通工作区的 File 菜单和模型右键菜单共用模型导出流程，支持选中模型／当前盘的 STL、可编辑 3MF，以及多选模型分别导出 STL。右键菜单按空白、单选、多选、修改体区分上下文：导入只在空白菜单出现，打开工程留在顶部 File 菜单；导出格式直接列为菜单项，不再套“文件／导出”子菜单。修改体的菜单明确导出其所属完整模型。STL 沿用 Orca 的正负体积布尔处理；布尔失败时提示仅导出正体积，不把修改体或辅助 Actor 当作实体。

保存工程写出全部模型和打印盘，包括未分配打印盘的实例；另存为成功后才更新保存路径，再次保存复用该路径。写入先生成同目录临时文件，失败或取消保留已有文件。分别导出 STL 使用模型名和实例 ID 命名，拒绝覆盖同名文件；部分失败时 Action 结果中的 `files` 列出已经成功的文件。

3MF 主体使用 Orca 原生工程写入器，保留部件角色、局部参数、实例变换、耗材配置及涂色。应用特有的纤维区域编辑数据、实例名称和耗材继承方式存入 `Metadata/GPlatform/model-editing.json`（版本 1），由本应用恢复；不识别该扩展的第三方程序只读取原生工程内容。扩展缺失／过期不阻止原生工程读取，诊断会说明扩展未恢复。切片页的 G-code／gcode.3mf 导出仍用于打印任务，与可编辑工程保存分别处理。

模型导出的文件内容、往返和真实 UI 验收需随现行用例重新建立。

## Orca 原生探针

探针适配器及原生 CMake 目标位于 `tests/orca/`。从 App 根目录使用本平台的产品预设配置并启用
`GEOPLATFORM_BUILD_ORCA_NATIVE_PROBES=ON`，然后构建所需探针。用 CTest 执行检查时同时启用 `GEOPLATFORM_BUILD_TESTS=ON`。
原版探针的历史导入记录保存在 `tools/orca/first_orca_import.json`。
