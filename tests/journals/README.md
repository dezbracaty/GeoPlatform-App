# Journal 回归场景

[Journal 业务回归场景](../../docs/regression-scenarios.md) 记录默认业务场景的用户操作与检查点。
实际运行的共享场景由所选 TestAssets 提供，位于 `tests/TestAssets/scenarios/`。

从 App 根目录用 `cmake -DTEST_ASSETS_REF='<资产分支或完整 SHA>' -P cmake/thirdparty/fetch_test_assets.cmake`
准备资产；不传引用时只预检，不下载或更新。用 `python3 tools/run_acceptance.py --list` 查看实际可运行的场景。
正式执行和结果判定见 [应用验收架构](../../docs/acceptance.md)。
