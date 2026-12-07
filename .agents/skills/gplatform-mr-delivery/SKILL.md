---
name: gplatform-mr-delivery
description: GPlatform 同名功能分支、依赖 gitlink、跨仓提交推送及关联 PR 验收。
---

# 多仓分支与 MR 交付

先读 [App 开发约定](../../../AGENTS.md) 和[应用验收](../../../docs/acceptance.md)。

- 核对各仓分支、源码 SHA、未提交改动、PR 目标和本次授权，保留用户已有改动。
- 实际修改的源码库使用同名功能分支。按子到父提交及推送，用完整 gitlink SHA 固定依赖，确认子提交可从远端获取。
- 双平台回归记录实际宿主和 App 候选，测试资产和 SDK 按平台固定完整 SHA。
- 使用正式 CMake presets 和 Journal Server 入口。核对实际候选、场景集合及逐例证据，再判断检查与门禁是否通过。
- 分别报告提交推送、实际测试和合并状态。提交、推送、发起 PR、合并和发布按各自授权执行。
