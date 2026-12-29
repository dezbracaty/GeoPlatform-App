# 构建模式、运行来源与检查

App 路径相对 `APP_ROOT`；完整源码宿主用 `HOST_ROOT` 明示。

## 三种构建边界

| 模式 | 实际入口 | 主要产物/输入 |
| --- | --- | --- |
| 完整宿主 | `HOST_ROOT/CMakeLists.txt` 和 presets | 产品预设先编译并发布 SDK，再从 `App/` 调用同名预设。原生 `source-release`、`source-debug` 提供完整源码和私有检查入口 |
| 独立 App | `CMakeLists.txt` 和 presets | 无 Foundation target 时进入 `cmake/GeoPlatformSDKConsumer.cmake`；编译应用与 Orca 源码，消费 SDK |
| Orca 单独 | `ThirdParty/OrcaSlicer/CMakeLists.txt` 和自身 presets | 公共 libslicer 库和按需测试；没有原版 wx GUI |

独立 App 的 SDK 使用 `<架构>/<配置>/sdk-build.json`；必须通过 `GEOPLATFORM_SDK_ROOT` 显式选择 checkout 或文件包 SDK 目录，没有 SDK 子模块默认路径。先核对真实槽位、LFS 是否已物化及元数据，不靠文件夹名推断兼容。

## 现有入口的职责

- `CMakePresets.json` 与构建目标拥有项目级构建选择；先确认它们能否直接表达本次任务。
- `cmake/GeoPlatformBuildInputs.cmake` 处理标准输入，`cmake/GeoPlatformThirdParty.cmake` 组合生产/消费共用的依赖 recipe，`cmake/GeoPlatformCacheContract.cmake` 检查缓存约定。
- 配置和编译从所选源码根目录执行该项目的 CMake configure/build presets。
- `cmake/GeoPlatformUniversal.cmake` 调用现有 universal 脚本组合薄架构；部署使用当前 CMake 和 App 脚本入口。

先区分命令/机器选择错误与共享构建逻辑缺陷。个人路径沿既有本机配置表达；确需 recipe 修复时检查直接受影响的生产与消费模式。避免复制 recipe、新建另一套 PATH/Qt 探测、手工拼链接命令，或为一次排错加入永久全局开关。
有效缓存可以增量复用；必须更换源目录/ABI 时选择匹配 build tree 或新的隔离目录。已定位为某个 cache 的失配只处理该范围，不同时删掉其他架构与机器级依赖缓存。

## 选 preset 与环境

macOS 独立 App 的普通预设按架构显式选择 `release-<arch>` 或 `debug-<arch>`，输出位于 `build-<arch>-Release` 或 `build-<arch>-Debug`。Installer 使用对应架构的 Release 树，回归由 `build-regression` 调度到启用测试的本机架构 Release 树。Windows 独立 App 回归在 `build-regression` 中构建和测试。
Windows/Linux 宿主产品的 SDK 生产目录为 `build-sdk-Release` 和 `build-sdk-Debug`，共享包为 `build-product-sdk/package`，App 产物在 `App/build-Release` 和 `App/build-Debug`。宿主源码预设沿用宿主的 `build-Release` 和 `build-Debug`。
`cmake/GeoPlatformBuildInputs.cmake` 在 project 前处理输入；Windows 必须提供包含 `Qt6Config.cmake` 的 `Qt6_DIR`，并使用 MSVC 与匹配 Qt。macOS/Linux 使用标准 Qt 查找输入；不要写死个人安装路径。
cache/命令行值优先，环境只初始化未定义项。Windows 诊断缺 Qt、工具链不匹配和 SDK 契约时保留当前选择，不静默切换另一套安装。
MSVC/Ninja 通过共享 `GeoPlatformMsvcDependencies.cmake` 和 `msvc_includes.py` 将本地化 `/showIncludes` 依赖行统一为 Ninja 使用的 UTF-8 前缀，保留编译参数、普通诊断、退出码及用户已有 launcher。仅设置 `VSLANG=1033` 在未安装英文编译器资源时无效。首次切换会使相关编译命令失效并重新编译；复用旧缓存时用 Ninja 的只读 `-t deps` 确认头文件依赖实际被记录，不能只检查链接成功。
Ninja、Python、Git/LFS 与各平台工具按当前构建诊断检查；依赖缓存由 CMake recipe 管理，不无条件删除机器级缓存。

## libslicer 与增量来源

`GeoPlatformThirdParty.cmake` 将仓库里的 OrcaSlicer 加入宿主或独立 App 的同一套 CMake 构建。库沿用当前 preset 的架构与配置，Ninja 管理增量编译，Orca 的安装规则在 build 阶段把运行库和资源部署到当前构建目录的 `libslicer/install/`。
在当前 `CMakeCache.txt` 核对 `CMAKE_HOME_DIRECTORY`、`CMAKE_BUILD_TYPE`、`Qt6_DIR`、`GEOPLATFORM_SDK_ROOT`、`GEOPLATFORM_LIBSLICER_SOURCE_DIR` 和 `GEOPLATFORM_LIBSLICER_INSTALL_DIR`，再核对 App 实际加载的库。

## 找到实际运行产物

`CMakeLists.txt` 从 `CMAKE_CURRENT_BINARY_DIR` 推导应用路径。宿主将 App 加入自己的 binary 子目录，独立 App 则从自己的根构建，输出不能混用。
macOS 确认 `.app/Contents/MacOS/GeoPlatform`、Frameworks、插件/QML 和资源；Windows 确认可执行文件目录与部署 DLL。必要时使用 `otool -L`、`ldd` 或 Windows 工具检查动态加载来源，并比较相关文件哈希。
universal 由 `cmake/GeoPlatformUniversal.cmake` 与 `scripts/build_macos_universal.py` 组合两个薄架构并检查；它不是把多架构值塞进每个依赖 cache。SDK 按薄架构分别生产。

## 按当前模式选择测试

- 完整宿主：用 `cmake --preset source-release -DGEOPLATFORM_BUILD_TESTS=ON`，然后用 `cmake --build --preset source-release --target geoplatform_build geoplatform_basic_checks`。目标和测试注册在 `HOST_ROOT/Core/tests/CMakeLists.txt` 及各子模块。
- 独立 App：`GEOPLATFORM_BUILD_SDK_CHECKS=ON`，当前提供 `FileImportFormatCheck`、`StartupAdmissionCheck`、`SDKConsumerExtensionCheck`、`PrimitivePickCheck`。
- Orca：自身 `LIBSLICER_BUILD_TESTS` 与 Catch2/CTest 目标。

先启用对应选项并构建有关 executable target，再用 `ctest --test-dir <build-dir> -N` 查实际测试，使用 `-R` 执行相关子集。测试名可能与 executable 不同。
QML/offscreen、真实 OpenGL、完整窗口与 Journal 验收各有范围。测试缺失时确认模式/选项/依赖，不用空 CTest 列表或“没有失败”冒充通过。
