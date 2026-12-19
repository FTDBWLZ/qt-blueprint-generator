# PR #76 · Windows 实机截图

[返回增量审核](README.md)　·　[查看测试记录](verification.md)

前 30 张原图来自 `4f1c1a9` 在 Windows 上运行的 Qt 组件。验收工具通过真实按键、按钮和编辑器操作触发各步骤，直接捕获相应窗口的内容。编辑器界面采用中文、浅色主题和 100% 缩放。各场景使用独立的临时工程，目录名和批次 ID 会随场景变化。

`local-fixture` 是本地替身。生成结果取自[仓库的候选样例](https://github.com/FTDBWLZ/qt-blueprint-generator/tree/4f1c1a99f71b911304a25d4838cb048f637e18b8/tests/fixtures/p2b-qt-generation/candidates)，没有连接外部 AI 服务。运行与停止两图记录的是编辑器对实际子进程的控制。

<details>
<summary><strong>新建、查找与保存</strong> · 5 张</summary>

**01**　欢迎页提供离线示例、新建工程和打开工程，可直接拖入本地蓝图。

[![欢迎页提供离线示例、新建工程和打开工程，可直接拖入本地蓝图](shots/01-welcome.png)](shots/01-welcome.png)

**02**　新建时默认选中内置 Qt Widgets 库，列出一个目标及四种节点。

[![新建时默认选中内置 Qt Widgets 库，列出一个目标及四种节点](shots/02-builtin.png)](shots/02-builtin.png)

**03**　在四节点工程按 Ctrl+F 查找类型前缀，按 Enter 定位到第 2 项 Compute。

[![在四节点工程按 Ctrl+F 查找类型前缀，按 Enter 定位到第 2 项 Compute](shots/04-search.png)](shots/04-search.png)

**04**　修改工程名称后按 F5，左上显示「蓝图 已保存并验证」。同时检查已保存文件中的名称和编译结果。

[![修改工程名称后按 F5，左上显示「蓝图 已保存并验证」](shots/05-f5-write.png)](shots/05-f5-write.png)

**05**　未再修改就第二次按 F5，状态区显示「检查通过。蓝图已具备生成条件。」

[![未再修改就第二次按 F5，状态区显示「检查通过](shots/05-f5.png)](shots/05-f5.png)

</details>

<details>
<summary><strong>从生成计划到手动停止</strong> · 5 张</summary>

**06**　预览勾选 Compute、Result，计划请求两次。服务地址和模型均为离线替身的测试配置。

[![预览勾选 Compute、Result，计划请求两次](shots/12-plan.png)](shots/12-plan.png)

**07**　第一个模块已返回，先审阅候选文件。左侧显示新增代码，右侧可添加批注。

[![第一个模块已返回，先审阅候选文件](shots/13-review.png)](shots/13-review.png)

**08**　接受 Compute 后文件标记为「已接受」，右下仍提供「停止后续生成」。

[![接受 Compute 后文件标记为「已接受」，右下仍提供「停止后续生成」](shots/14-accepted.png)](shots/14-accepted.png)

**09**　点击后按钮变为「已停止后续生成」。关闭窗口后检查调用记录，只有 Compute 一次。

[![点击后按钮变为「已停止后续生成」](shots/15-stopped.png)](shots/15-stopped.png)

**10**　手动重开计划后 Compute 保持已接受，只有 Result 被选中。

[![手动重开计划后 Compute 保持已接受，只有 Result 被选中](shots/16-remaining.png)](shots/16-remaining.png)

</details>

<details>
<summary><strong>暂停、取消和恢复</strong> · 3 张</summary>

**11**　不做决定就关闭窗口，选择待审阅的 Compute 可恢复原会话。恢复时没有新增请求。

[![不做决定就关闭窗口，选择待审阅的 Compute 可恢复原会话](shots/09-resume.png)](shots/09-resume.png)

**12**　取消剩余候选后，Compute 标记为「已拒绝」且未勾选。手动取消 Result 的勾选后，请求数为 0。

[![取消剩余候选后，Compute 标记为「已拒绝」且未勾选](shots/10-cancel.png)](shots/10-cancel.png)

**13**　从 AI 菜单恢复审阅并添加批注，返工前需确认服务与模型。这里只记录批注，没有发起返工。

[![从 AI 菜单恢复审阅并添加批注，返工前需确认服务与模型](shots/11-direct-resume.png)](shots/11-direct-resume.png)

</details>

<details>
<summary><strong>输出目录与运行</strong> · 6 张</summary>

**14**　首次准备输出目录，工作区、构建目录和空导出目录各自独立。

[![首次准备输出目录，工作区、构建目录和空导出目录各自独立](shots/06-folders.png)](shots/06-folders.png)

**15**　改选已有构建目录下的子目录，状态栏提示另选位置，三个路径保持原样。

[![改选已有构建目录下的子目录，状态栏提示另选位置，三个路径保持原样](shots/07-blocked.png)](shots/07-blocked.png)

**16**　重新选择原父目录，生成另一套同级目录，首套数据保留。

[![重新选择原父目录，生成另一套同级目录，首套数据保留](shots/08-sibling.png)](shots/08-sibling.png)

**17**　在审阅窗口逐个接受两个模块后，构建及导出成功，运行按钮启用。

[![在审阅窗口逐个接受两个模块后，构建及导出成功，运行按钮启用](shots/17-built.png)](shots/17-built.png)

**18**　确认后启动实际的 generated_app.exe。工具栏变为「停止」，右下角显示运行状态。

[![确认后启动实际的 generated_app.exe](shots/18-running.png)](shots/18-running.png)

**19**　停止后进程退出，日志显示「应用已停止」，工具栏恢复为「运行」。

[![停止后进程退出，日志显示「应用已停止」，工具栏恢复为「运行」](shots/19-runtime-stop.png)](shots/19-runtime-stop.png)

</details>

<details>
<summary><strong>离线示例与保护区</strong> · 4 张</summary>

**20**　离线审阅使用随包示例文件，没有模型返工输入区。

[![离线审阅使用随包示例文件，没有模型返工输入区](shots/21-offline-review.png)](shots/21-offline-review.png)

**21**　接受第一个文件后重新打开工程，界面显示 1/2 并提示审阅结果页。

[![接受第一个文件后重新打开工程，界面显示 1/2 并提示审阅结果页](shots/22-reopened.png)](shots/22-reopened.png)

**22**　第二个文件接受后进度达到 2/2。离线示例始终没有创建模型客户端。

[![第二个文件接受后进度达到 2/2](shots/23-completed.png)](shots/23-completed.png)

**23**　在临时工程修改受保护的 src/main.cpp 再接受候选，审阅窗口显示一致性检查失败。手动修改保留，候选没有写入正式目录。

[![在临时工程修改受保护的 src/main.cpp 再接受候选，审阅窗口显示一致性检查失败](shots/24-protected.png)](shots/24-protected.png)

</details>

<details>
<summary><strong>边界复现</strong> · 7 张</summary>

**24**　同一工作区内，进程 B 取消 Result，计划显示已拒绝且未勾选。

[![同一工作区内，进程 B 取消 Result，计划显示已拒绝且未勾选](shots/edge-process-b-cancelled.png)](shots/edge-process-b-cancelled.png)

**25**　随后进程 A 接受 Compute 并关窗，Result 又收到了新候选。调用次序见核验记录。

[![随后进程 A 接受 Compute 并关窗，Result 又收到了新候选](shots/edge-process-a-retry.png)](shots/edge-process-a-retry.png)

**26**　已取消同一模块 16 次，重新手动勾选 Compute 仍能点击「开始生成」。

[![已取消同一模块 16 次，重新手动勾选 Compute 仍能点击「开始生成」](shots/edge-retry-plan.png)](shots/edge-retry-plan.png)

**27**　同一工作区逐次生成并取消 Compute 共 16 次，第 17 次返回候选后显示 Too many review lineages。

[![同一工作区逐次生成并取消 Compute 共 16 次，第 17 次返回候选后显示 Too many review lineages](shots/edge-retry-limit.png)](shots/edge-retry-limit.png)

**28**　重开工程并从菜单恢复审阅后，文件仍为此前的「已拒绝」。新批次 ID 没有进入审阅历史。

[![重开工程并从菜单恢复审阅后，文件仍为此前的「已拒绝」](shots/edge-limit-resume.png)](shots/edge-limit-resume.png)

**29**　新开窗口把离线示例建进普通工程预留的 export 文件夹。路径中能看到嵌套的示例目录。

[![新开窗口把离线示例建进普通工程预留的 export 文件夹](shots/edge-example-in-export.png)](shots/edge-example-in-export.png)

**30**　回到原工程导出，日志提示 Export target must be empty。换一个空目录后导出成功。

[![回到原工程导出，日志提示 Export target must be empty](shots/edge-refused-export.png)](shots/edge-refused-export.png)

</details>

### 导出示例的实际结果页

**31**　单独编译本轮导出工程时，另用 Qt 验收程序加载导出工程原有的工作流控制器和两个模块。下面是结果页按默认大小呈现的原图。读取窗口内的两个标签，文本为 `P2B runtime`，计数为 `2`。

[![导出示例显示 P2B runtime 和 2](shots/25-result-page.png)](shots/25-result-page.png)
