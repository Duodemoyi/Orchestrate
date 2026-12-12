# 架构与边界

C++17、Qt 6 Widgets、SQLite，面向 Windows x64。采用原生控件与按需子进程，不依赖浏览器内核或常驻渲染服务。

| 位置 | 职责 |
| --- | --- |
| `app/src/ui`、`widgets` | 主题、整窗背景、动效、内容工作区、Markdown 编辑、记录插图与文字着色、公式展示。 |
| `app/src/pages` | 主页、项目、工具、剪贴板及各内容页。`WorkspaceNavigator` 按页面类型跳转，记录主动打开的对象。 |
| `app/src/clipboard`、`ocr` | 剪贴板监听与编解码、快捷剪贴板浮窗、Windows 本地截图识字。 |
| `app/src/data` | 数据库连接、schema 迁移及项目／工具／剪贴板仓储。 |
| `app/src/automation` | JSON 声明解析、命令身份匹配、参数表单、进程执行、运行结果关联和状态读取。 |
| `app/src/git` | 只读仓库查询、路径处理、异步读取与取消。 |
| `app/src/update`、`app/updater` | 发布查询、下载校验、目录替换、重启确认与回滚。 |
| `app/src/platform` | Windows、托盘、自启、快捷键与本地文件访问。 |

## 关键约定

- SQLite 连接由 `AppDatabase` 持有，仓储共用事务；外部工具不直接操作客户端数据库。
- 工具身份是稳定 `id` 加执行目标；命令是配置，一次执行是“工具运行”，业务状态由工具的 JSON 快照提供。
- “协作记录”包含标题、摘要和正文；项目目录绑定不要求是 Git 仓库。
- 返回和模块切换保留内容实例，关闭才释放；异步结果不得访问已销毁对象或覆盖新选择。
- 主题库在首次打开或手动刷新时请求扩展主题目录。扩展主题由配色 JSON 及可选的图标、开场、侧栏 PNG 和整窗背景 PNG/GIF 组成，安装前校验，启动时从本地读取。
- `UiTheme` 将已选主题转换为多尺寸图标和开场素材。冷启动与侧栏重播共用 `StartupSplash`，只有冷启动会进入主页并触发更新健康检查。Windows 上 `PortableLauncher` 在主页首次可见和图标改变时更新便携目录内的快捷方式，保留 EXE 和用户自建或改过的快捷方式。
- `RunCoordinator` 在进程内按运行标识收敛普通、外部终端和后台结果，后台启动器退出后在限时内读取关联状态。`DesktopNotificationService` 通过 Windows 托盘请求显示通知。调度、凭证和业务锁由工具管理。
- schema 11 在同一事务内更新声明、命令身份和提醒偏好。`WorkspaceRepository` 按稳定标识保存最近访问和个人提醒，`PersonalNoteEditor` 在保存成功后才允许外部导航。
- 数据库就绪后，`StartupCoordinator` 在显示主窗口前先隐藏工作区、铺满不透明的 `StartupSplash`。开场随主窗口调整大小，结束时原地显示主页并移除开场层。若播放中最小化或收起到托盘，首次恢复至可见主页后再确认更新启动成功。
- Git 查询不执行 fetch、checkout、reset 等写入操作。外部命令按独立参数传递，使用目标环境已有认证。
- `OrchestrateMath.exe` 离线、按需运行，完成后退出；失败保留公式原文。
- 主程序与测试复用生产静态库；构建产物、个人数据和本地工具运行状态与源码隔离。

相关说明：[工具协议](automation-tool-contract-v1.md) · [数据与更新](data-and-updates.md) · [测试](../app/tests/README.md)。
