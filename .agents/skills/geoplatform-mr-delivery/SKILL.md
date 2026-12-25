---
name: geoplatform-mr-delivery
description: GeoPlatform 同名功能分支、依赖 gitlink、跨仓提交推送及关联 PR 验收。
---

# 多仓分支与 MR 交付

先读 [App 开发约定](../../../AGENTS.md) 和[应用验收](../../../docs/acceptance.md)。

- 核对各仓分支、源码 SHA、未提交改动、源码仓 MR 目标主线 `3dprinter`（SDK 使用 `macos`/`windows` 发布分支，TestAssets 正式分支为 `main`） 和本次授权，保留用户已有改动。
- 实际修改的源码库使用同名功能分支。按子到父提交及推送，用完整 gitlink SHA 固定依赖，确认子提交可从远端获取，及时提交推送父仓库对应 gitlink，不升级无关依赖。
- 双平台回归记录实际宿主和 App 候选，TestAssets `main` 固定同一个完整 SHA，各平台 SDK 分别固定实际完整 SHA 或可核验的候选包身份。
- 使用正式 CMake presets 和 Journal Server 入口。核对实际候选、场景集合及逐例证据，再判断检查与门禁是否通过。
- 分别报告提交推送、实际 MR/head、Mac mini 与 Windows 完整回归、服务端必需检查及分支保护实际状态和合并状态。遵循 App 开发约定链接的完整宿主统一提交与合并流程，不将设计或尚未落实的自动门禁当成现有功能。提交、推送、发起 PR、合并和发布按各自授权执行。
