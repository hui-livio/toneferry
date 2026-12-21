<!--
可用中文或英文填写。删除不适用的条目。纯文档改动可只保留变更说明和复核结果。
Write in Chinese or English. Remove sections that do not apply. For documentation-only changes, a summary and review results are enough.
-->

## 变更说明 / Summary

<!--
为什么需要改动？用户或调用方会观察到什么变化？
Why is this change needed? What will users or callers notice?
-->

关联任务或 Issue / Related task or issue:

## 影响范围与审查重点 / Scope and review focus

<!--
指出受影响的模块、调用路径和需要重点审查的决策。
Identify affected modules, call paths, and decisions that need closer review.

涉及接口、存储或插件协议时，说明兼容性、迁移和回滚方式。
For API, storage, or plugin protocol changes, explain compatibility, migration, and rollback.

涉及桌面 UI 时，附同条件前后截图及键盘和无障碍验证结果。
For desktop UI changes, attach before-and-after screenshots taken under the same conditions and report keyboard and accessibility checks.

若回退到 Qt，链接审查记录，说明核对过的 Fluent-Qt 组件、能力缺口、回退范围和复验条件。
For a Qt fallback, link the review record covering the Fluent-Qt components evaluated, the capability gap, the fallback scope, and when to retest.
-->

## 验证结果 / Verification

<!--
写明环境、构建预设和实际执行的命令。修复缺陷时，列出触发条件、复现步骤、预期结果和回归用例。
Include the environment, build preset, and commands run. For bug fixes, describe the trigger, reproduction steps, expected result, and regression test.
-->

| 验证项 / Check | 命令或操作 / Command or steps | 实际结果与证据 / Result and evidence |
| --- | --- | --- |
| | | |

<!--
单列失败、禁用或未执行的项目，说明原因和补验条件。测试关闭时保留回归用例设计。
List failed, disabled, or skipped checks separately. Explain why and when to rerun them. If testing is disabled, include the planned regression cases.
-->

## 风险与待办 / Risks and follow-up

<!--
记录已知影响、问题级别和跟踪链接。无遗留问题时填写“无”。
List known impacts, severity levels, and tracking links. Write “None” if nothing remains open.
-->

## 合入前自查 / Pre-merge checklist

- [ ] 已审查完整差异、受影响的调用路径和已有断言。 / I reviewed the full diff, affected call paths, and existing assertions.
- [ ] 已核对适用的 AGENTS.md 约定，并按需更新接口文档、构建配置和测试。 / I checked the applicable AGENTS.md guidelines and updated API docs, build configuration, and tests as needed.
- [ ] 无未解决的 P0/P1，发现的 P0/P1 均已上报、修复并复查。 / All P0/P1 issues have been reported, fixed, and rechecked. None remain open.
