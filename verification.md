# PR #76 · Windows 测试记录

[审核结论与复现步骤](README.md)　·　[31 张实机截图](screenshots.md)

## 验收环境

- 测试日期为 2026 年 12 月 19 日。通过 Git 同步后，本地与 PR 源分支均为 [`4f1c1a99f71b911304a25d4838cb048f637e18b8`](https://github.com/FTDBWLZ/qt-blueprint-generator/commit/4f1c1a99f71b911304a25d4838cb048f637e18b8)。相对[上次验收提交](https://github.com/FTDBWLZ/qt-blueprint-generator/commit/23fcfd802c1f3c0631eecdc45af7be19068fc183)增加 16 个提交，涉及 43 个文件。PR 目标分支为 `refactor/p2e-0-retire-v1`。
- 使用 Windows x64、Qt 6.9.3、MinGW 13.1.0、CMake 4.3.0、Ninja 1.12.1、Node 24.22.3、npm 11.16.0 和 Vitest 5.0.4。在新目录配置、构建并执行 Windows 打包目标。手动联网 AI 集成选项关闭。
- 界面验收工具在代码仓库外运行，链接同一次构建的 `BlueprintEditorCore`，用 Windows Qt 平台、隔离的配置和临时工程操作控件。图像通过 Qt 窗口抓取接口直接保存。另行启动了独立包中的原始可执行文件，核对打包结果。
- [四节点工程](https://github.com/FTDBWLZ/qt-blueprint-generator/blob/4f1c1a99f71b911304a25d4838cb048f637e18b8/tests/fixtures/p2b-qt-generation/blueprint.json)配合[内置节点库](https://github.com/FTDBWLZ/qt-blueprint-generator/blob/4f1c1a99f71b911304a25d4838cb048f637e18b8/examples/blueprint-v2-editor/trust.json)或仓库原有测试声明使用。采用内置库时，样例插件锁取自该库。`V2CandidateClient` 记录节点请求并返回[本地样例代码](https://github.com/FTDBWLZ/qt-blueprint-generator/tree/4f1c1a99f71b911304a25d4838cb048f637e18b8/tests/fixtures/p2b-qt-generation/candidates)。所有请求数均为替身调用数，未使用商业模型或真实密钥。

## 关键操作记录

场景相互独立。每行计数都从该场景第一次操作开始计算。

| 场景 | 实际观察 |
| --- | --- |
| 接受 Compute → 停止后续生成 → 关闭审阅 | 只调用 Compute 一次。已接受文件与样例逐字节一致。停止前后的生成清单一致，Result 实现文件不存在。 |
| 手动重开上述计划 | Compute 不可重复勾选。选中剩下的 Result 后，累计调用顺序为 Compute → Result。 |
| 关闭未决审阅 → 从计划恢复 | 关闭和恢复没有请求 Result，也没有再次请求 Compute。累计 1 次。 |
| 取消候选 → 重新勾选 Compute → 从菜单恢复并批注 | 取消后保持 1 次。主动重试后累计 2 次。恢复和保存批注后仍为 2 次，返工确认框默认未选。 |
| 两个独立进程共用工作区 | A 调用 Compute，B 调用 Result 后取消。A 从磁盘确认取消已写入，随后接受 Compute 并关窗，仍调用 Result。两个进程共 3 次。 |
| 同一节点重复取消 | 16 次取消后，第 17 次调用产生第 17 个批次。清单中 16 个已取消，1 个仍活动。活动批次 ID 未写入审阅历史。恢复后调用数仍为 17，只显示已拒绝的旧版本。 |
| 离线示例 | 接受 1 项 → 重新打开 → 接受第 2 项。创建模型客户端 0 次，调用 0 次。 |
| 保护区检查 | 生成、接受后停止、接受完成、构建导出及停止应用后，对照同一份清单逐项计算 SHA-256，15/15 文件一致。另在临时工程中修改受保护的 `src/main.cpp`，接受被拒，修改保留，队列未请求下个模块。 |
| 输出路径 | 拒绝已有输出根、工作区、构建目录、导出目录、构建深层子目录及蓝图工程目录。再次选原父目录得到独立同级输出。把已有构建目录手填为导出目标会提示非空，构建缓存内容保持原样。 |
| 运行 | Ninja 完成 11 个构建步骤，导出 19 个文件，包含生成清单，不含独立的候选目录、审阅目录、构建缓存或程序文件。确认运行后观察到 `generated_app.exe` 子进程和停止按钮。停止后进程退出。 |

## Windows 独立启动

1. 确认打包前后可执行文件的 SHA-256 一致。核对程序的 Windows 图标资源（7 个图标条目和图标组）、Qt 应用图标、平台插件、Node 和 Reader 文件。
2. 在单次验收进程内将 PATH 限定为 Windows 系统目录，并移除开发用的 Qt 插件目录、Node 和 CMake 环境设置。确认无法通过 PATH 找到 Node、qmake 或 CMake。
3. 启动打包的 `BlueprintEditor.exe`。进程进入空闲并可响应，实际加载的 Qt Core、Gui、Widgets、Network、Windows 平台插件及三个 MinGW 运行库均位于包内。验收后关闭该空白测试进程。
4. 在相同环境下用包内 Node 直接执行随包 Reader。节点目录返回 1 个目标及 4 种节点。中文工程创建成功，结果为 `loaded`、可写且语义检查通过。

编辑器独立启动与编译生成工程分开验证。后者使用本机 Qt、CMake、编译器和 Ninja。编辑器启动的子进程使用 Qt 离屏平台验证启动和停止。另将本轮导出的工程单独编译，在 Windows Qt 平台核对结果页。运行验证采用默认输出位置和单配置生成器。本轮未覆盖一台全新安装的 Windows、其他桌面系统或在线模型的服务行为。

## 导出工程补验

在新的构建目录中独立编译本轮导出的示例，随工程提供的 `scaffold_smoke` 通过（1/1）。复核导出清单中全部 15 个受保护文件和两个已接受的模块实现，内容与预期一致。验收工具使用导出的原始工作流控制器和模块启动页面，核对两个可见的标签分别为 `P2B runtime` 和 `2`，随后关闭窗口。[查看结果页](shots/25-result-page.png)

## 全量回归

TypeScript 类型检查成功。Vitest 共 19 个文件、581/581 项通过。CTest 在新构建目录下 4 路并行运行，耗时 636.34 秒，40 组通过、0 组失败。下面的耗时取自本次 CTest 的 JUnit 记录，各组时间不能相加作为总耗时。

**跳过项与补测**　`runtime_launcher` 下 7 项通过，`rejectsLinkedDirectory` 因本机不能创建目录符号链接而跳过。另用 Windows 目录联接实测了配置路径别名、双方嵌套路径、同级及父目录，以及构建目录被替换后的登记和启动。别名重叠与目录替换被拒，同级及父目录可用。原符号链接用例仍记为跳过。

| CTest 测试组 | 结果 | 耗时（秒） |
| --- | --- | ---: |
| `workspace_main_integration` | 通过 | 44.44 |
| `workspace_browser` | 通过 | 22.22 |
| `blueprint_project_store` | 通过 | 1.40 |
| `blueprint_persistence` | 通过 | 148.16 |
| `editor_theme` | 通过 | 1.50 |
| `generation_workflow` | 通过 | 58.86 |
| `candidate_review_dialog` | 通过 | 13.84 |
| `p2c_review_ui` | 通过 | 23.37 |
| `generation_controller` | 通过 | 11.68 |
| `generation_regenerate` | 通过 | 14.15 |
| `ai_settings_dialog` | 通过 | 1.73 |
| `ai_provider_settings` | 通过 | 0.49 |
| `openai_compatible_client` | 通过 | 2.01 |
| `ai_connection_tester` | 通过 | 1.75 |
| `language_switch` | 通过 | 1.73 |
| `theme_switch` | 通过 | 6.28 |
| `end_to_end` | 通过 | 57.92 |
| `project_exporter` | 通过 | 92.50 |
| `external_code_importer` | 通过 | 14.69 |
| `project_scaffolder` | 通过 | 47.12 |
| `smoke` | 通过 | 1.41 |
| `blueprint_document` | 通过 | 0.47 |
| `blueprint_validator` | 通过 | 1.43 |
| `ir_compiler` | 通过 | 0.59 |
| `prompt_compiler` | 通过 | 0.46 |
| `generation_service` | 通过 | 2.04 |
| `manual_ai_integration_offline` | 通过 | 3.72 |
| `runtime_assembly` | 通过 | 8.39 |
| `runtime_end_to_end` | 通过 | 268.53 |
| `blueprint_v2_canvas` | 通过 · 19 项 | 10.38 |
| `blueprint_v2_layout` | 通过 | 4.79 |
| `blueprint_v2_gui` | 通过 · 126 项 | 483.97 |
| `blueprint_v2_project` | 通过 · 8 项 | 26.12 |
| `blueprint_v2_runtime` | 通过 · 22 项 | 16.56 |
| `p2d_editor_integration` | 通过 · 22 项 | 214.57 |
| `review_store` | 通过 | 14.78 |
| `blueprint_v2_canvas_fractional_dpi` | 通过 · 19 项 | 9.61 |
| `validation_diagnostics_dialog` | 通过 | 1.04 |
| `runtime_launcher` | 通过 · 7 项通过，1 项跳过 | 10.94 |
| `reader_dependencies` | 通过 | 0.47 |
