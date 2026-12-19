# PR #76 · Windows 增量审核

[维护者的验收清单](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/76#issuecomment-7867000196)　·　[16 个提交的差异](https://github.com/FTDBWLZ/qt-blueprint-generator/compare/23fcfd802c1f3c0631eecdc45af7be19068fc183...4f1c1a99f71b911304a25d4838cb048f637e18b8)　·　[31 张实机截图](screenshots.md)　·　[完整测试记录](verification.md)

**单窗口主流程通过。** 从上次验收的 `23fcfd8` 同步到 `4f1c1a9` 后重新构建。接受第一个模块再停止，已接受文件保持原样，没有请求第二个模块。两处额外测试发现了可能浪费模型请求的情况，建议优先复核。

本次只做审核与验证，PR 代码保持 `4f1c1a9`。全部生成请求使用本地模型替身，未调用外部 AI 服务。

| 验收项 | 实测结果 | 截图 |
| --- | --- | --- |
| 内置节点库、新建工程 | 默认载入 Qt Widgets 的 4 种节点，成功创建中文工程。 | [内置库](shots/02-builtin.png) |
| 节点搜索、F5 | Ctrl+F 可按节点和类型定位，Enter 与 Shift+Enter 切换结果。有改动时保存并编译，无改动时检查且不重写文件。 | [搜索](shots/04-search.png) · [保存](shots/05-f5-write.png) · [检查](shots/05-f5.png) |
| 批量生成、审阅、取消与恢复 | 正常队列依次生成两个模块。恢复未决审阅不新增请求。取消后需手动勾选重试。从菜单恢复并添加批注时，返工确认框默认未选。 | [计划](shots/12-plan.png) · [恢复](shots/09-resume.png) · [取消](shots/10-cancel.png) · [批注](shots/11-direct-resume.png) |
| 接受后停止 | 接受 Compute → 停止后续生成 → 关窗。共 1 次调用，生成清单和文件字节不变。主动重开后仅勾选 Result。 | [接受](shots/14-accepted.png) · [停止](shots/15-stopped.png) · [剩余任务](shots/16-remaining.png) |
| 准备输出目录 | 嵌套路径被拒，原路径保留。同一父目录可生成第二套同级目录。欢迎页入口另见下文。 | [拦截](shots/07-blocked.png) · [同级目录](shots/08-sibling.png) |
| 构建、导出、运行与停止 | 完成构建和 19 个文件的导出。确认后启动实际子进程，停止后进程退出。导出工程可独立编译，结果页显示 P2B runtime 和 2。 | [构建](shots/17-built.png) · [运行](shots/18-running.png) · [停止](shots/19-runtime-stop.png) · [结果页](shots/25-result-page.png) |
| Windows 资源及独立启动 | 核对图标资源。仅保留系统目录的 PATH，独立包启动并加载包内依赖，随包 Reader 可以创建中文工程。 | [欢迎页](shots/01-welcome.png) · [启动核验](verification.md) |
| 离线保护与保护区 | 离线示例从 1/2 恢复到 2/2，创建模型客户端 0 次。15 个受保护文件哈希一致。手动改动受保护文件后接受被拒，原改动保留。 | [重开](shots/22-reopened.png) · [完成](shots/23-completed.png) · [保护拦截](shots/24-protected.png) |

**全量回归**　CTest 40/40 组通过，含 126 项蓝图界面测试。TypeScript 类型检查通过，Vitest 19 个文件共 581/581 项通过。运行器有 1 项目录符号链接用例因系统限制跳过，另用 Windows 目录联接补测通过。详见[逐组记录与验证范围](verification.md)。

## 优先复核的两处请求行为

### 1. 两个进程共用工作区，后续模块取消后仍被另一队列请求

1. A、B 打开同一蓝图和工作区。A 勾选 Compute 与 Result，停留在 Compute 审阅窗口。
2. B 单独生成 Result 并选择「取消剩余候选」。B 的计划显示 Result 已拒绝且未勾选。A 已能从磁盘读到本次取消。
3. A 接受 Compute 并关窗，未再次勾选 Result。A 自动请求了 Result。实测顺序是 A 的 Compute、B 的 Result、A 的 Result，共 3 次。

**影响与建议**　共享工作区时，旧计划可能消费一次已取消模块的请求。建议继续队列前检查该模块的审阅状态是否自确认计划以来发生变化，遇到新取消时暂停并要求重新确认。临时可让每个工作区只保留一个生成中的实例。

[B 已取消](shots/edge-process-b-cancelled.png) · [A 再次请求](shots/edge-process-a-retry.png) · [队列推进](https://github.com/FTDBWLZ/qt-blueprint-generator/blob/4f1c1a99f71b911304a25d4838cb048f637e18b8/src/app/main_window.cpp#L2803-L2828) · [模块状态判定](https://github.com/FTDBWLZ/qt-blueprint-generator/blob/4f1c1a99f71b911304a25d4838cb048f637e18b8/src/app/generation_plan_dialog.cpp#L175-L180)

### 2. 同一模块第 17 次独立生成完成后才发现审阅历史已满

1. 在同一工作区只选择 Compute，按「生成 → 取消剩余候选 → 手动重新勾选」重复 16 次。第 17 次仍可点击「开始生成」。
2. 本地替身收到第 17 次调用，随后出现 `Too many review lineages`。清单有 16 个已取消批次和 1 个活动批次，新 ID 没有进入审阅历史。
3. 重开工程后，从菜单恢复只能看到此前已拒绝的版本。生成计划仍可再次手动勾选重试。

**影响与建议**　这里统计独立生成，不含一次审阅内的多轮返工。16 条历史的限制在基线已存在。建议在请求前检查容量，发现未关联审阅的活动批次时优先提供恢复指引。

[仍可生成](shots/edge-retry-plan.png) · [达到上限](shots/edge-retry-limit.png) · [重开结果](shots/edge-limit-resume.png) · [基线限制](https://github.com/FTDBWLZ/qt-blueprint-generator/blob/23fcfd802c1f3c0631eecdc45af7be19068fc183/src/generation/review_store.cpp#L617) · [当前审阅入口](https://github.com/FTDBWLZ/qt-blueprint-generator/blob/4f1c1a99f71b911304a25d4838cb048f637e18b8/src/app/main_window.cpp#L883-L898)

## 两处目录与文件选择问题

### 3. 离线示例可占用普通工程预留的空导出目录

普通工程先准备输出目录。另开窗口，在欢迎页用「体验离线示例」选择原工程的空 `export` 作为父目录。示例会在其中创建一套子目录。回到原工程导出，日志提示 `Export target must be empty`。核对原有文件后确认没有覆盖，另选空的同级目录即可导出。

建议让离线示例的父目录选择也检查现有输出树。此场景与「准备输出目录」按钮的重复创建检查分开验证。

[示例进入 export](shots/edge-example-in-export.png) · [原工程导出被拒](shots/edge-refused-export.png) · [两个入口的检查](https://github.com/FTDBWLZ/qt-blueprint-generator/blob/4f1c1a99f71b911304a25d4838cb048f637e18b8/src/app/editor_example.cpp#L204-L250)

### 4. 外部节点库路径末尾的全角空格会改变读取目标

在同一目录放置一个有效的 `trust.json`，再创建名称末尾多一个全角空格（U+3000）的无效 JSON 文件。新建工程时选择外部 JSON，手动输入第二个完整路径。输入框保留该空格，但实际加载了第一个文件，创建按钮也已启用。该路径处理逻辑在 `23fcfd8` 已存在。

建议按输入的精确路径读取，找不到对应文件时提示确认。内置节点库流程不受此特例影响。

[基线路径处理](https://github.com/FTDBWLZ/qt-blueprint-generator/blob/23fcfd802c1f3c0631eecdc45af7be19068fc183/src/app/blueprint_v2_project_dialog.cpp#L223) · [当前路径处理](https://github.com/FTDBWLZ/qt-blueprint-generator/blob/4f1c1a99f71b911304a25d4838cb048f637e18b8/src/app/blueprint_v2_project_dialog.cpp#L245-L255)
